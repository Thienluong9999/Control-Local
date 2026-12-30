#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "common/app_modes.hpp"
#include "common/config.hpp"
#include "common/ipc.hpp"
#include "common/types.hpp"
#include "common/win_utils.hpp"
#include "controllers/controller_registry.hpp"
#include "daemon/ai_bridge.hpp"
#include "daemon/app_profiler.hpp"
#include "daemon/fps_etw.hpp"
#include "daemon/fps_metrics.hpp"
#include "daemon/safety_guard.hpp"
#include "daemon/storage_scanner.hpp"
#include "daemon/telemetry_nvml.hpp"
#include "daemon/telemetry_win.hpp"
#include "daemon/tiny_ml.hpp"
#include "daemon/tray_and_hud.hpp"

namespace {

using namespace cl;

std::vector<std::string> collect_configured_ai_stop_names(const AiProfilesConfig& ai_cfg) {
    std::vector<std::string> names;
    for (const auto& p : ai_cfg.profiles) {
        for (const auto& n : p.stop_processes) {
            if (!n.empty()) names.push_back(n);
        }
    }
    for (const auto& e : ai_cfg.extensions) {
        for (const auto& n : e.stop_processes) {
            if (!n.empty()) names.push_back(n);
        }
    }
    return names;
}

bool is_shell_or_self_proc(std::string_view exe_or_name) {
    if (exe_or_name.empty()) return false;
    const std::string base = win::basename_lower(exe_or_name);
    return base == "dwm.exe" || base == "explorer.exe" || base == "csrss.exe" ||
           base == "controllocal.exe" || base == "searchhost.exe" ||
           base == "shellexperiencehost.exe" || base == "startmenuexperiencehost.exe";
}

void merge_json_non_null(nlohmann::json& dst, const nlohmann::json& src) {
    if (!dst.is_object() || !src.is_object()) return;
    for (auto it = src.begin(); it != src.end(); ++it) {
        if (it.value().is_null()) continue;
        auto dit = dst.find(it.key());
        if (dit != dst.end() && dit->is_object() && it.value().is_object()) {
            merge_json_non_null(*dit, it.value());
        } else {
            dst[it.key()] = it.value();
        }
    }
}

bool is_non_contending_desktop_app(std::string_view exe_or_name, std::string_view category) {
    if (category == "browser" || category == "coding") return true;
    if (exe_or_name.empty()) return false;
    const std::string base = win::basename_lower(exe_or_name);
    return base == "chrome.exe" || base == "msedge.exe" || base == "brave.exe" ||
           base == "firefox.exe" || base == "opera.exe" || base == "vivaldi.exe" ||
           base == "code.exe" || base == "cursor.exe" || base == "antigravity.exe" ||
           base == "discord.exe" || base == "telegram.exe" || base == "zalo.exe" ||
           base == "slack.exe" || base == "teams.exe" || base == "ms-teams.exe";
}

// Strict lock order: state_mtx -> profiles_mtx -> safety_mtx
// Never hold any lock across WinHTTP, IPC, process spawn, or disk flushes.
struct DaemonApp {
    AppConfigBundle cfg;
    std::filesystem::path model_path;
    std::filesystem::path csv_path;
    std::filesystem::path profiles_path;
    std::filesystem::path audit_path;
    std::filesystem::path paused_path;

    std::unique_ptr<AppProfiler> profiler;
    TinyGatekeeper ml;
    std::unique_ptr<SafetyGuard> safety;
    ControllerRegistry registry;
    std::unique_ptr<AiBridge> ai_bridge;
    StorageScanner storage_scanner;
    FpsMetricsEngine fps_metrics{GetCurrentProcessId()};
    GameActivityDetector game_detector;
    FpsEtwMonitor fps_etw{&fps_metrics};
    ipc::IpcServer ipc_server;
    TrayAndHud tray;

    std::mutex state_mtx;
    TelemetrySnapshot telemetry;
    std::vector<ProcessInfo> top_processes;
    MlDecision ml_decision;
    OperatingMode active_mode = OperatingMode::Auto;
    bool elevated_task_installed = false;
    bool autostart_enabled = false;
    bool retrain_in_progress = false;
    std::string last_retrain_status = "idle";
    bool bg_group_paused = false;
    bool last_game_detected = false;
    bool fps_osd_visible_now = false;
    bool fps_osd_preview_now = false;
    bool fps_osd_suppress_bar = false;

    std::atomic<bool> fps_manual_override_set{false};
    std::atomic<bool> fps_manual_override_show{false};
    std::atomic<bool> fps_osd_drag_unlocked{false};
    std::atomic<int64_t> preview_until_ms{0};
    std::atomic<bool> etw_op_in_flight{false};
    std::atomic<int64_t> etw_retry_after_ms{0};

    std::atomic<bool> stop_flag{false};
    std::thread worker_thread;
    std::mutex bg_jobs_mtx;
    std::condition_variable bg_jobs_cv;
    size_t active_bg_jobs = 0;

    // Hysteresis tracking (worker thread only; self_shed_active is atomic for IPC/tray readers)
    int64_t gpu_high_since_ms = 0;
    int64_t thermal_high_since_ms = 0;
    int64_t shed_clear_since_ms = 0;
    int64_t ml_shed_since_ms = 0;
    std::atomic<bool> self_shed_active{false};
    int64_t last_auto_trim_ms = 0;
    int64_t last_ai_oom_warn_ms = 0;
    int64_t ai_oom_since_ms = 0;
    int64_t last_thermal_alert_ms = 0;
    int64_t last_profile_save_ms = 0;
    int64_t last_proc_poll_ms = 0;
    int64_t last_task_check_ms = 0;
    int64_t last_spark_ms = 0;
    MlClass last_logged_class = MlClass::IdleNoop;

    struct FileStamp {
        std::wstring path;
        int64_t mtime_ticks = 0;
        bool exists = false;
        bool operator==(const FileStamp& o) const {
            return exists == o.exists && mtime_ticks == o.mtime_ticks && path == o.path;
        }
        bool operator!=(const FileStamp& o) const { return !(*this == o); }
    };
    std::mutex stamp_mtx;
    FileStamp last_ai_profiles_stamp;
    FileStamp last_rules_stamp;

    static FileStamp query_file_stamp(const std::filesystem::path& p) {
        FileStamp st;
        st.path = p.wstring();
        std::error_code ec;
        if (std::filesystem::is_regular_file(p, ec) && !ec) {
            auto ft = std::filesystem::last_write_time(p, ec);
            if (!ec) {
                st.exists = true;
                st.mtime_ticks = ft.time_since_epoch().count();
            }
        }
        return st;
    }

    void record_ai_profiles_stamp() {
        FileStamp st = query_file_stamp(active_ai_profiles_config_path(cfg.root));
        std::lock_guard<std::mutex> lk(stamp_mtx);
        last_ai_profiles_stamp = std::move(st);
    }

    void record_rules_stamp() {
        FileStamp st = query_file_stamp(active_rules_config_path(cfg.root));
        std::lock_guard<std::mutex> lk(stamp_mtx);
        last_rules_stamp = std::move(st);
    }

    void maybe_hot_reload_configs() {
        bool ai_changed = false;
        bool rules_changed = false;
        FileStamp cur_ai = query_file_stamp(active_ai_profiles_config_path(cfg.root));
        FileStamp cur_rules = query_file_stamp(active_rules_config_path(cfg.root));
        {
            std::lock_guard<std::mutex> lk(stamp_mtx);
            if (cur_ai != last_ai_profiles_stamp) ai_changed = true;
            if (cur_rules != last_rules_stamp) rules_changed = true;
        }
        bool hud_dirty = false;
        if (ai_changed) {
            AiProfilesConfig reloaded;
            if (try_load_ai_profiles_config(cfg.root, reloaded)) {
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    cfg.ai_profiles = reloaded;
                }
                update_configured_ai_stop_names(collect_configured_ai_stop_names(reloaded));
                {
                    std::lock_guard<std::mutex> lk(stamp_mtx);
                    last_ai_profiles_stamp = cur_ai;
                }
                hud_dirty = true;
            }
        }
        if (rules_changed) {
            RulesConfig reloaded;
            if (try_load_rules_config(cfg.root, reloaded)) {
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    cfg.rules = reloaded;
                }
                if (safety) safety->update_timeout_sec(reloaded.proposal_timeout_sec);
                {
                    std::lock_guard<std::mutex> lk(stamp_mtx);
                    last_rules_stamp = cur_rules;
                }
                hud_dirty = true;
            }
        }
        if (hud_dirty) {
            push_hud_state_now();
        }
    }

    ActionResult run_elevated(const std::string& cmd, const nlohmann::json& extra) {
        if (!win::is_elevated_task_installed()) {
            return {false, false, "", "Elevated task 'ControlLocalElevated' is not installed. Run scripts/install_elevated_task.ps1 once.", ""};
        }
        std::string nonce = win::generate_id("elv");
        nlohmann::json req = extra.is_object() ? extra : nlohmann::json::object();
        req["cmd"] = cmd;
        req["nonce"] = nonce;
        req["timestamp_ms"] = win::now_epoch_ms();

        auto req_path = cfg.root / "data" / "elevated_req.json";
        auto res_path = cfg.root / "data" / "elevated_res.json";
        DeleteFileW(res_path.c_str());
        if (!win::write_json_file_atomic(req_path, req)) {
            return {false, false, "", "Failed to write elevated request file", ""};
        }
        if (!win::trigger_elevated_task()) {
            DeleteFileW(req_path.c_str());
            return {false, false, "", "Failed to trigger ControlLocalElevated task", ""};
        }
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (std::chrono::steady_clock::now() < deadline) {
            if (auto res_opt = win::read_json_file(res_path)) {
                if (res_opt->value("nonce", "") == nonce) {
                    bool ok = res_opt->value("ok", false);
                    std::string msg = res_opt->value("message", "");
                    DeleteFileW(res_path.c_str());
                    return {ok, false, "", msg, ""};
                }
            }
            Sleep(100);
        }
        return {false, false, "", "Timed out waiting for cl_elevated response", ""};
    }

    bool init() {
        cfg.root = win::project_root();
        cfg = load_config_bundle(cfg.root);
        record_ai_profiles_stamp();
        record_rules_stamp();
        update_configured_ai_stop_names(collect_configured_ai_stop_names(cfg.ai_profiles));
        model_path = cfg.root / "config" / "gatekeeper_model.json";
        csv_path = cfg.root / "data" / "telemetry.csv";
        profiles_path = cfg.root / "data" / "app_profiles.json";
        audit_path = cfg.root / "logs" / "audit.jsonl";
        paused_path = cfg.root / "data" / "paused_apps.json";

        profiler = std::make_unique<AppProfiler>(profiles_path);
        profiler->load();

        ml.load_model(model_path);

        safety = std::make_unique<SafetyGuard>(audit_path, cfg.allowlist, cfg.actions, profiler.get());
        safety->update_timeout_sec(cfg.rules.proposal_timeout_sec);

        auto ctx = std::make_shared<ControllerContext>();
        ctx->root = cfg.root;
        ctx->allowlist = cfg.allowlist;
        ctx->is_user_pinned = [this](const std::string& exe) { return profiler->is_user_pinned(exe); };
        ctx->is_protected_process = [this](uint32_t pid, const std::string& exe, bool for_kill) {
            uint32_t fg_pid = 0;
            std::string fg_exe;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                fg_pid = telemetry.fg_pid;
                fg_exe = telemetry.fg_exe_path;
            }
            return safety->is_protected_process(pid, exe, fg_pid, fg_exe, for_kill);
        };
        ctx->get_profile_bg_policy = [this](const std::string& exe) {
            return profiler->get_bg_policy(exe);
        };
        ctx->set_profile_bg_policy = [this](const std::string& exe, const std::string& policy, const std::string& origin, std::string& err) {
            return profiler->set_bg_policy(exe, policy, origin, err);
        };
        ctx->list_processes = [this]() {
            std::lock_guard<std::mutex> lk(state_mtx);
            return top_processes;
        };
        ctx->get_telemetry = [this]() {
            std::lock_guard<std::mutex> lk(state_mtx);
            return telemetry;
        };
        ctx->get_rules = [this]() {
            std::lock_guard<std::mutex> lk(state_mtx);
            return cfg.rules;
        };
        ctx->get_ai_profiles = [this]() {
            std::lock_guard<std::mutex> lk(state_mtx);
            return cfg.ai_profiles;
        };
        ctx->run_elevated = [this](const std::string& cmd, const nlohmann::json& extra) {
            return run_elevated(cmd, extra);
        };
        ctx->is_elevated_installed = [this]() {
            std::lock_guard<std::mutex> lk(state_mtx);
            return elevated_task_installed;
        };
        ctx->prepare_for_ai = [this](const nlohmann::json& params) {
            return submit_action({"memory", "prepare_for_ai", "", params, "rule", "Auto pre-start AI RAM prep"});
        };
        ctx->is_path_safe_to_delete = [this](const std::string& raw_path, std::string& out_reason) {
            return safety->is_path_safe_to_delete(raw_path, out_reason);
        };
        ctx->notify_alert = [this](const std::string& msg) {
            tray.show_notification("Control Local Alert", msg);
        };

        registry.register_controller(make_gpu_routing_controller(ctx));
        registry.register_controller(make_local_ai_controller(ctx));
        registry.register_controller(make_memory_controller(ctx));
        registry.register_controller(make_power_plan_controller(ctx));
        registry.register_controller(make_service_controller(ctx));
        registry.register_controller(make_background_apps_controller(ctx));
        registry.register_controller(make_thermal_guard_controller(ctx));
        registry.register_controller(make_storage_controller(ctx));

        storage_scanner.set_elevated_callback([this](const nlohmann::json& extra) {
            ElevatedStorageCallbackResult out;
            auto scan_out_path = cfg.root / "data" / "elevated_scan_out.json";
            DeleteFileW(scan_out_path.c_str());

            if (!win::is_elevated_task_installed()) {
                out.ok = false;
                out.message = "Elevated task 'ControlLocalElevated' is not installed. Run scripts/install_elevated_task.ps1 once.";
                return out;
            }
            std::string nonce = win::generate_id("scan");
            nlohmann::json req = extra.is_object() ? extra : nlohmann::json::object();
            req["cmd"] = "storage-deep-scan";
            req["nonce"] = nonce;
            req["timestamp_ms"] = win::now_epoch_ms();

            auto req_path = cfg.root / "data" / "elevated_req.json";
            auto res_path = cfg.root / "data" / "elevated_res.json";
            DeleteFileW(res_path.c_str());
            if (!win::write_json_file_atomic(req_path, req)) {
                out.ok = false;
                out.message = "Failed to write elevated scan request";
                return out;
            }
            if (!win::trigger_elevated_task()) {
                DeleteFileW(req_path.c_str());
                out.ok = false;
                out.message = "Failed to trigger ControlLocalElevated task";
                return out;
            }

            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(25);
            while (std::chrono::steady_clock::now() < deadline) {
                if (auto sout = win::read_json_file(scan_out_path)) {
                    if (sout->value("nonce", "") == nonce) {
                        out.ok = sout->value("ok", false);
                        out.message = sout->value("message", "");
                        out.used_admin_mft = sout->value("used_admin_mft", false);
                        out.files_scanned = sout->value("files_scanned", uint64_t{0});
                        out.dirs_scanned = sout->value("dirs_scanned", uint64_t{0});
                        out.elapsed_ms = sout->value("elapsed_ms", uint64_t{0});
                        if (auto it = sout->find("candidates"); it != sout->end() && it->is_array()) {
                            try { out.candidates = it->get<std::vector<StorageCandidate>>(); } catch (...) {}
                        }
                        DeleteFileW(scan_out_path.c_str());
                        DeleteFileW(res_path.c_str());
                        return out;
                    }
                }
                Sleep(100);
            }
            out.ok = false;
            out.message = "Timed out waiting for elevated read-only scan";
            return out;
        });

        ai_bridge = std::make_unique<AiBridge>(cfg.root, safety.get(), profiler.get());
        elevated_task_installed = win::is_elevated_task_installed();
        autostart_enabled = win::is_autostart_enabled();

        auto paused = win::read_json_file(paused_path);
        bg_group_paused = paused && paused->is_array() && !paused->empty();

        // Start IPC server
        ipc_server.start([this](const std::string& cmd, const nlohmann::json& payload) {
            return handle_ipc(cmd, payload);
        });

        // Start Tray + Mini Hardware Bar
        TrayCallbacks tcb;
        tcb.on_set_mode = [this](OperatingMode m) { set_mode(m); };
        tcb.on_trim_ram = [this]() {
            ActionRequest r{"memory", "trim_background_apps", "", nlohmann::json::object(), "user", "Tray/HUD Trim"};
            submit_action(r);
        };
        tcb.on_stop_ai = [this]() {
            ActionRequest r{"local_ai", "stop_ai", "", nlohmann::json::object(), "user", "Tray/HUD Stop AI"};
            submit_action(r);
        };
        tcb.on_toggle_bg_pause = [this]() {
            bool paused_now = false;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                paused_now = bg_group_paused;
            }
            ActionRequest r{"bg_apps", paused_now ? "restore_bg_group" : "pause_bg_group", "", nlohmann::json::object(), "user", "Tray/HUD Bg Toggle"};
            auto res = submit_action(r);
            if (res.ok) {
                std::lock_guard<std::mutex> lk(state_mtx);
                bg_group_paused = !paused_now;
            }
            push_hud_state_now();
        };
        tcb.on_open_ui = [this]() { launch_ui(""); };
        tcb.on_open_approvals = [this]() { launch_ui("--tab=approvals"); };
        tcb.on_open_osd_settings = [this]() { launch_ui("--tab=osd"); };
        tcb.on_start_game_mode = [this]() {
            OperatingMode cur = OperatingMode::Auto;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cur = active_mode;
            }
            set_mode(cur == OperatingMode::Gaming ? OperatingMode::Auto : OperatingMode::Gaming);
        };
        tcb.on_start_ai_mode = [this]() {
            OperatingMode cur = OperatingMode::Auto;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cur = active_mode;
            }
            set_mode(cur == OperatingMode::AiCoding ? OperatingMode::Auto : OperatingMode::AiCoding);
        };
        tcb.on_hud_dock_changed = [this](const std::string& edge, int x, int y) {
            RulesConfig updated;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cfg.rules.hud_dock_edge = edge;
                cfg.rules.hud_pos_x = x;
                cfg.rules.hud_pos_y = y;
                updated = cfg.rules;
            }
            save_rules_config(cfg.root, updated);
        };
        tcb.on_toggle_autostart = [this](bool enabled) {
            apply_autostart(enabled);
        };
        tcb.on_install_elevated_task = [this]() {
            if (win::is_elevated_task_installed()) {
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    elevated_task_installed = true;
                }
                push_hud_state_now();
                return;
            }
            if (!win::launch_self_elevated_arg(L"--install-task")) {
                tray.show_notification("Control Local", "Could not start UAC prompt to install admin task.");
            }
        };
        tcb.on_permissions_applied = [this](bool apply_changes, bool enable_autostart, bool install_admin, bool mark_done) {
            if (apply_changes) {
                apply_autostart(enable_autostart);
                if (install_admin && !win::is_elevated_task_installed()) {
                    if (!win::launch_self_elevated_arg(L"--install-task")) {
                        tray.show_notification("Control Local", "Could not start UAC prompt to install admin task.");
                    }
                }
            }
            if (mark_done) {
                RulesConfig updated;
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    cfg.rules.onboarding_done = true;
                    updated = cfg.rules;
                }
                save_rules_config(cfg.root, updated);
            }
            push_hud_state_now();
        };
        tcb.on_uninstall = [this]() {
            launch_uninstaller(false, false);
        };
        tcb.on_quit = [this]() { tray.request_quit(); };
        tcb.on_toggle_fps_osd = [this]() { toggle_fps_overlay(std::nullopt); };
        tcb.on_cycle_osd_layout = [this]() { cycle_osd_layout(); };
        tcb.on_toggle_osd_drag = [this]() {
            bool next = !fps_osd_drag_unlocked.load();
            fps_osd_drag_unlocked.store(next);
            if (next) {
                fps_manual_override_set.store(true);
                fps_manual_override_show.store(true);
            }
            push_hud_state_now();
        };
        tcb.on_osd_drag_lock_changed = [this](bool unlocked) {
            fps_osd_drag_unlocked.store(unlocked);
        };
        tcb.on_sample_fps = [this](int64_t now_ms) -> FpsTelemetry {
            FpsTelemetry f = fps_metrics.snapshot(now_ms);
            f.etw_running = fps_etw.is_running();
            f.needs_etw_permission = fps_etw.needs_permission();
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                f.game_detected = last_game_detected;
            }
            return f;
        };
        tcb.on_reset_fps_stats = [this]() {
            fps_metrics.reset_session();
            push_hud_state_now();
        };
        tcb.on_preview_osd = [this]() { trigger_osd_preview(30); };
        tcb.on_update_osd_config = [this](const OsdConfig& osd) { apply_osd_config(osd); };
        std::string init_edge;
        int init_x = -1;
        int init_y = -1;
        bool onboarding_done = false;
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            init_edge = cfg.rules.hud_dock_edge;
            init_x = cfg.rules.hud_pos_x;
            init_y = cfg.rules.hud_pos_y;
            onboarding_done = cfg.rules.onboarding_done;
        }
        tray.init(GetModuleHandleW(nullptr), std::move(tcb), init_edge, init_x, init_y);
        push_hud_state_now();
        if (!onboarding_done) {
            tray.schedule_first_run_dialog();
        }

        worker_thread = std::thread([this]() { telemetry_loop(); });
        return true;
    }

    void shutdown() {
        storage_scanner.cancel();
        storage_scanner.wait_idle();
        storage_scanner.purge_session_cache();
        stop_flag.store(true);
        if (worker_thread.joinable()) worker_thread.join();
        ipc_server.stop();
        fps_etw.stop();
        {
            std::unique_lock<std::mutex> lk(bg_jobs_mtx);
            bg_jobs_cv.wait(lk, [this]() { return active_bg_jobs == 0; });
        }
        fps_etw.stop();
        if (profiler) profiler->save();
    }

    void apply_autostart(bool enabled) {
        bool ok = win::set_autostart_enabled(enabled);
        bool actual = win::is_autostart_enabled();
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            autostart_enabled = actual;
        }
        push_hud_state_now();
        if (!ok) {
            tray.show_notification("Control Local", "Failed to update Windows auto-start entry.");
        }
    }

    bool launch_uninstaller(bool confirmed, bool purge_data) {
        auto exe = win::self_exe_path();
        if (exe.empty()) return false;
        std::wstring cmd = L"\"" + exe.wstring() + L"\" --uninstall";
        if (confirmed) cmd += L" --confirmed";
        if (purge_data) cmd += L" --purge-data";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr,
                            exe.parent_path().c_str(), &si, &pi)) {
            return false;
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }

    void launch_ui(const std::string& extra_args = "") {
        auto self = win::self_exe_path();
        if (self.empty()) {
            tray.show_notification("Control Local", "Failed to locate ControlLocal.exe.");
            return;
        }
        std::wstring cmd = L"\"" + self.wstring() + L"\" --ui";
        if (!extra_args.empty()) {
            cmd += L" " + win::utf8_to_wide(extra_args);
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, win::exe_dir().c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    static void close_ui_gracefully() {
        HWND ui_hwnd = FindWindowW(L"ControlLocalMainUiWnd", nullptr);
        if (!ui_hwnd) return;
        DWORD wpid = 0;
        GetWindowThreadProcessId(ui_hwnd, &wpid);
        if (wpid == 0 || wpid == GetCurrentProcessId()) return;
        PostMessageW(ui_hwnd, WM_CLOSE, 0, 0);
        for (int i = 0; i < 10; ++i) {
            if (!win::is_process_running(wpid)) return;
            Sleep(100);
        }
        win::terminate_process_fast(wpid, 0);
    }

    ActionResult submit_action(const ActionRequest& req) {
        OperatingMode mode;
        uint32_t fg_pid = 0;
        std::string fg_exe;
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            mode = active_mode;
            fg_pid = telemetry.fg_pid;
            fg_exe = telemetry.fg_exe_path;
        }
        return safety->submit(req, registry, mode, fg_pid, fg_exe);
    }

    void sanitize_osd_config(OsdConfig& osd) {
        if (osd.layout != "card" && osd.layout != "msi" &&
            osd.layout != "strip" && osd.layout != "minimal") {
            osd.layout = "card";
        }
        if (osd.corner != "top_left" && osd.corner != "top_right" &&
            osd.corner != "bottom_left" && osd.corner != "bottom_right" && osd.corner != "custom") {
            osd.corner = "top_left";
        }
        if (osd.theme != "modern" && osd.theme != "msi_classic" &&
            osd.theme != "neon" && osd.theme != "mono") {
            osd.theme = "modern";
        }
        if (osd.graph_mode != "frametime" && osd.graph_mode != "fps") osd.graph_mode = "frametime";
        osd.opacity_pct = std::clamp(osd.opacity_pct, 0, 90);
        osd.exit_delay_sec = std::clamp(osd.exit_delay_sec, 1, 8);
        osd.scale_pct = std::clamp(osd.scale_pct, 85, 140);
        osd.refresh_hz = (osd.refresh_hz <= 3) ? 2 : (osd.refresh_hz <= 6 ? 4 : 8);
        osd.graph_height_px = (osd.graph_height_px <= 29) ? 24 : (osd.graph_height_px <= 41 ? 34 : 48);
    }

    void sync_etw_async(bool want_run) {
        if (stop_flag.load()) return;
        int64_t now = win::now_epoch_ms();
        bool running = fps_etw.is_running();
        if (want_run == running) return;
        if (want_run && now < etw_retry_after_ms.load()) return;
        bool expected = false;
        if (!etw_op_in_flight.compare_exchange_strong(expected, true)) return;

        spawn_bg_job([this, want_run]() {
            struct Guard {
                std::atomic<bool>& flag;
                ~Guard() { flag.store(false); }
            } g{etw_op_in_flight};
            if (want_run) {
                auto elev_start = [this]() {
                    return run_elevated("fps-etw-start", nlohmann::json::object()).ok;
                };
                auto elev_stop = [this]() {
                    run_elevated("fps-etw-stop", nlohmann::json::object());
                };
                if (!fps_etw.start(elev_start, elev_stop)) {
                    etw_retry_after_ms.store(win::now_epoch_ms() + 15000);
                } else {
                    etw_retry_after_ms.store(0);
                }
            } else {
                fps_etw.stop();
            }
        });
    }

    void compute_osd_flags_locked(int64_t now_ms, bool& vis, bool& prev, bool& suppress) const {
        prev = (now_ms < preview_until_ms.load());
        bool man_set = fps_manual_override_set.load();
        bool man_show = fps_manual_override_show.load();
        bool auto_show = cfg.rules.osd.enabled && cfg.rules.osd.auto_switch_on_game && last_game_detected;
        vis = prev ? true : (man_set ? man_show : auto_show);
        suppress = vis && !prev && last_game_detected && cfg.rules.osd.hide_mini_bar_in_game;
    }

    void apply_osd_config(OsdConfig osd) {
        sanitize_osd_config(osd);
        RulesConfig updated;
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            cfg.rules.osd = osd;
            updated = cfg.rules;
        }
        save_rules_config(cfg.root, updated);
        if (win::now_epoch_ms() < preview_until_ms.load()) {
            preview_until_ms.store(win::now_epoch_ms() + 30000);
        }
        push_hud_state_now();
    }

    void toggle_fps_overlay(std::optional<bool> explicit_vis) {
        bool next_vis = false;
        bool in_game_now = false;
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            bool cur_v = false, cur_p = false, cur_s = false;
            compute_osd_flags_locked(win::now_epoch_ms(), cur_v, cur_p, cur_s);
            next_vis = explicit_vis.has_value() ? *explicit_vis : !cur_v;
            in_game_now = last_game_detected;
        }
        if (!next_vis) {
            preview_until_ms.store(0);
            fps_osd_drag_unlocked.store(false);
            if (!in_game_now) {
                fps_manual_override_set.store(false);
            } else {
                fps_manual_override_set.store(true);
                fps_manual_override_show.store(false);
            }
        } else {
            fps_manual_override_set.store(true);
            fps_manual_override_show.store(true);
        }
        sync_etw_async(next_vis);
        push_hud_state_now();
    }

    void cycle_osd_layout() {
        OsdConfig next;
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            next = cfg.rules.osd;
        }
        if (next.layout == "card") next.layout = "msi";
        else if (next.layout == "msi") next.layout = "strip";
        else if (next.layout == "strip") next.layout = "minimal";
        else next.layout = "card";
        apply_osd_config(next);
    }

    void trigger_osd_preview(int duration_sec) {
        int secs = std::clamp(duration_sec, 0, 60);
        if (secs == 0) preview_until_ms.store(0);
        else preview_until_ms.store(win::now_epoch_ms() + secs * 1000LL);
        push_hud_state_now();
    }

    void push_hud_state_now() {
        HudState hs;
        int64_t now = win::now_epoch_ms();
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            compute_osd_flags_locked(now, fps_osd_visible_now, fps_osd_preview_now, fps_osd_suppress_bar);
            hs.telemetry = telemetry;
            hs.telemetry.fps.etw_running = fps_etw.is_running();
            hs.telemetry.fps.needs_etw_permission = fps_etw.needs_permission();
            hs.telemetry.fps.game_detected = last_game_detected;
            hs.mode = active_mode;
            hs.self_shed = self_shed_active.load();
            hs.bg_paused = bg_group_paused;
            hs.auto_hide_fullscreen = cfg.rules.hud_auto_hide_fullscreen;
            hs.ram_warn_gb = cfg.rules.ram_warn_gb;
            hs.ram_critical_gb = cfg.rules.ram_critical_gb;
            hs.thermal_warn_c = cfg.rules.thermal_warn_c;
            hs.ram_is_flex_dual = cfg.rules.ram_is_flex_dual;
            hs.ram_dual_channel_limit_gb = cfg.rules.ram_dual_channel_limit_gb;
            hs.autostart_enabled = autostart_enabled;
            hs.elevated_installed = elevated_task_installed;
            hs.osd = cfg.rules.osd;
            hs.fps_osd_visible = fps_osd_visible_now;
            hs.fps_osd_preview = fps_osd_preview_now;
            hs.fps_osd_drag_unlocked = fps_osd_drag_unlocked.load();
            hs.suppressed_by_gaming_osd = fps_osd_suppress_bar;
            hs.ai_configured = is_local_ai_configured(cfg.ai_profiles, hs.telemetry);
        }
        hs.pending_count = safety ? safety->list_pending().size() : 0;
        hs.hud_visible = tray.is_hud_visible();
        tray.update_state(hs);
    }

    void set_mode(OperatingMode m) {
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            active_mode = m;
        }
        push_hud_state_now();

        if (m == OperatingMode::Gaming) {
            submit_action({"local_ai", "stop_ai", "", nlohmann::json::object(), "user", "Gaming mode"});
            submit_action({"power", "set_plan", "high_perf", {{"plan", "high_perf"}}, "user", "Gaming mode"});
            submit_action({"bg_apps", "pause_bg_group", "", nlohmann::json::object(), "user", "Gaming mode"});
            std::lock_guard<std::mutex> lk(state_mtx);
            bg_group_paused = true;
        } else if (m == OperatingMode::AiCoding) {
            submit_action({"power", "set_plan", "high_perf", {{"plan", "high_perf"}}, "user", "AI Coding mode"});
        } else if (m == OperatingMode::Eco) {
            submit_action({"local_ai", "stop_ai", "", nlohmann::json::object(), "user", "Eco mode"});
            submit_action({"power", "set_plan", "power_saver", {{"plan", "power_saver"}}, "user", "Eco mode"});
            submit_action({"memory", "trim_background_apps", "", nlohmann::json::object(), "user", "Eco mode"});
        } else if (m == OperatingMode::Auto) {
            bool was_paused = false;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                was_paused = bg_group_paused;
                bg_group_paused = false;
            }
            if (was_paused) {
                submit_action({"bg_apps", "restore_bg_group", "", nlohmann::json::object(), "user", "Auto mode restore"});
            }
        }
        push_hud_state_now();
    }

    void spawn_bg_job(std::function<void()> fn) {
        {
            std::lock_guard<std::mutex> lk(bg_jobs_mtx);
            ++active_bg_jobs;
        }
        std::thread([this, fn = std::move(fn)]() {
            struct JobDone {
                DaemonApp* app;
                ~JobDone() {
                    std::lock_guard<std::mutex> lk(app->bg_jobs_mtx);
                    if (app->active_bg_jobs > 0) --app->active_bg_jobs;
                    if (app->active_bg_jobs == 0) app->bg_jobs_cv.notify_all();
                }
            } done{this};
            fn();
        }).detach();
    }

    void trigger_retrain_async() {
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            if (retrain_in_progress) return;
            retrain_in_progress = true;
            last_retrain_status = "running";
        }
        spawn_bg_job([this]() {
            std::wstring py = L"python.exe";
            std::wstring script = (cfg.root / "tools" / "train_gatekeeper.py").wstring();
            std::wstring cmd = L"\"" + py + L"\" \"" + script + L"\" --retrain";
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            std::string status = "failed";
            if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                               cfg.root.c_str(), &si, &pi)) {
                WaitForSingleObject(pi.hProcess, 120000);
                DWORD code = 1;
                GetExitCodeProcess(pi.hProcess, &code);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                if (code == 0 && ml.load_model(model_path)) {
                    status = "ok (v" + std::to_string(ml.model_version()) + ")";
                } else {
                    status = "failed (exit=" + std::to_string(code) + ")";
                }
            }
            std::lock_guard<std::mutex> lk(state_mtx);
            retrain_in_progress = false;
            last_retrain_status = status;
        });
    }

    void trigger_spark_classify_async(const std::string& target_exe) {
        if (ai_bridge->is_busy()) return;
        TelemetrySnapshot snap;
        AiProfilesConfig ai_cfg;
        std::string rules_md, grammar;
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            snap = telemetry;
            ai_cfg = cfg.ai_profiles;
            rules_md = cfg.ai_rules_md;
            grammar = cfg.tool_grammar_gbnf;
        }
        spawn_bg_job([this, snap, target_exe, ai_cfg, rules_md, grammar]() {
            std::string msg;
            ai_bridge->classify_unknown_app(snap, target_exe, ai_cfg, rules_md, grammar, msg);
            tray.show_notification("Control Local AI", msg);
        });
    }

    nlohmann::json build_ml_stats() {
        MlStats s;
        s.model_version = ml.model_version();
        s.num_trees = ml.num_trees();
        TinyGatekeeper::read_csv_stats(csv_path, s.telemetry_rows, s.gold_label_rows, s.telemetry_file_mb);
        {
            std::lock_guard<std::mutex> lk(state_mtx);
            s.retrain_in_progress = retrain_in_progress;
            s.last_retrain_status = last_retrain_status;
        }
        return s;
    }

    nlohmann::json handle_ipc(const std::string& cmd, const nlohmann::json& payload) {
        auto ok_resp = [](nlohmann::json data) {
            return nlohmann::json{{"ok", true}, {"error", ""}, {"data", std::move(data)}};
        };
        auto err_resp = [](const std::string& err) {
            return nlohmann::json{{"ok", false}, {"error", err}, {"data", nlohmann::json::object()}};
        };

        if (cmd == "ping") {
            return ok_resp({{"pong", true}, {"version", "1.5.3"}});
        }

        if (cmd == "get_snapshot") {
            TelemetrySnapshot snap;
            std::vector<ProcessInfo> procs;
            MlDecision dec;
            OperatingMode mode;
            RulesConfig rules;
            bool task_ok = false;
            bool auto_ok = false;
            bool osd_vis = false;
            bool osd_prev = false;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                snap = telemetry;
                procs = top_processes;
                dec = ml_decision;
                mode = active_mode;
                rules = cfg.rules;
                task_ok = elevated_task_installed;
                auto_ok = autostart_enabled;
                bool sup = false;
                compute_osd_flags_locked(win::now_epoch_ms(), osd_vis, osd_prev, sup);
            }
            if (procs.size() > 80) procs.resize(80);
            auto profiles = profiler->list_all();
            if (profiles.size() > 150) profiles.resize(150);
            auto audits = safety->recent_audit(60);

            nlohmann::json data = {
                {"telemetry", snap},
                {"top_processes", procs},
                {"pending_approvals", safety->list_pending()},
                {"active_mode", mode},
                {"ml_decision", dec},
                {"ml_stats", build_ml_stats()},
                {"app_profiles", profiles},
                {"audit_recent", audits},
                {"rules", rules},
                {"hud_visible", tray.is_hud_visible()},
                {"fps_osd_visible", osd_vis},
                {"fps_osd_preview", osd_prev},
                {"fps_osd_drag_unlocked", fps_osd_drag_unlocked.load()},
                {"elevated_task_installed", task_ok},
                {"autostart_enabled", auto_ok}
            };
            // Keep framed IPC payload safely below kMaxFrameBytes (524288)
            if (procs.size() + profiles.size() + audits.size() > 200) {
                constexpr size_t kSafeSnapshotBytes = 480000;
                if (data.dump().size() > kSafeSnapshotBytes) {
                    while (audits.size() > 20 && data.dump().size() > kSafeSnapshotBytes) {
                        audits.resize(audits.size() / 2);
                        data["audit_recent"] = audits;
                    }
                    while (profiles.size() > 25 && data.dump().size() > kSafeSnapshotBytes) {
                        profiles.resize(profiles.size() / 2);
                        data["app_profiles"] = profiles;
                    }
                    while (procs.size() > 30 && data.dump().size() > kSafeSnapshotBytes) {
                        procs.resize(procs.size() / 2);
                        data["top_processes"] = procs;
                    }
                }
            }
            return ok_resp(std::move(data));
        }

        if (cmd == "execute_action") {
            ActionRequest req = payload.get<ActionRequest>();
            if (req.origin.empty()) req.origin = "user";
            ActionResult res = submit_action(req);
            if (res.ok && req.controller == "bg_apps") {
                if (req.action == "pause_bg_group") {
                    {
                        std::lock_guard<std::mutex> lk(state_mtx);
                        bg_group_paused = true;
                    }
                    push_hud_state_now();
                } else if (req.action == "restore_bg_group") {
                    {
                        std::lock_guard<std::mutex> lk(state_mtx);
                        bg_group_paused = false;
                    }
                    push_hud_state_now();
                }
            }
            return ok_resp(res);
        }

        if (cmd == "set_mode") {
            OperatingMode m = operating_mode_from_string(json_param(payload, "mode", "auto"));
            set_mode(m);
            return ok_resp({{"active_mode", m}});
        }

        if (cmd == "approve_proposal") {
            std::string pid = json_param(payload, "proposal_id", "");
            TelemetrySnapshot snap;
            OperatingMode mode;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                snap = telemetry;
                mode = active_mode;
            }
            auto res = safety->approve_proposal(pid, registry, mode, snap.fg_pid, snap.fg_exe_path);
            return ok_resp(res);
        }

        if (cmd == "reject_proposal") {
            std::string pid = json_param(payload, "proposal_id", "");
            bool ok = safety->reject_proposal(pid);
            if (ok) {
                TelemetrySnapshot snap;
                OperatingMode mode;
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    snap = telemetry;
                    mode = active_mode;
                }
                auto feats = TinyGatekeeper::extract_features(snap, mode);
                TinyGatekeeper::log_telemetry_sample(csv_path, feats, MlClass::IdleNoop, 5.0);
            }
            return ok_resp({{"ok", ok}});
        }

        if (cmd == "rollback_action") {
            std::string aid = json_param(payload, "audit_id", "");
            std::string tok = json_param(payload, "rollback_token", "");
            bool was_ml_origin = false;
            if (!aid.empty() || !tok.empty()) {
                for (const auto& ae : safety->recent_audit(200)) {
                    if ((!aid.empty() && ae.id == aid) || (!tok.empty() && ae.rollback_token == tok)) {
                        was_ml_origin = (ae.origin == "tiny_ml" || ae.origin == "spark_ai");
                        break;
                    }
                }
            }
            auto res = safety->rollback_action(aid, tok, registry);
            if (res.ok && was_ml_origin) {
                TelemetrySnapshot snap;
                OperatingMode mode;
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    snap = telemetry;
                    mode = active_mode;
                }
                auto feats = TinyGatekeeper::extract_features(snap, mode);
                TinyGatekeeper::log_telemetry_sample(csv_path, feats, MlClass::IdleNoop, 5.0);
            }
            return ok_resp(res);
        }

        if (cmd == "pin_app") {
            std::string exe = json_param(payload, "exe_path", "");
            if (exe.empty()) return err_resp("Missing exe_path");
            int pref = json_param(payload, "pinned_gpu_pref", 0);
            std::string policy = json_param(payload, "bg_policy", "keep_alive");
            std::string cat = json_param(payload, "category", "");
            auto prof = profiler->pin_app(exe, pref, policy, cat);
            if (pref == 1 || pref == 2) {
                submit_action({"gpu", "set_gpu_pref", exe, {{"gpu_pref", pref}}, "user", "Pin app"});
            }
            return ok_resp({{"profile", prof}});
        }

        if (cmd == "unpin_app") {
            std::string exe = json_param(payload, "exe_path", "");
            if (exe.empty()) return err_resp("Missing exe_path");
            bool ok = profiler->unpin_app(exe);
            return ok_resp({{"ok", ok}});
        }

        if (cmd == "toggle_hud") {
            if (payload.contains("visible") && payload["visible"].is_boolean()) {
                tray.set_hud_visible(payload["visible"].get<bool>());
            } else {
                tray.toggle_hud();
            }
            bool vis = tray.is_hud_visible();
            if (!vis) {
                EmptyWorkingSet(GetCurrentProcess());
            }
            return ok_resp({{"hud_visible", vis}});
        }

        if (cmd == "set_hud_dock") {
            std::string edge = win::to_lower_ascii(json_param(payload, "edge", "top"));
            if (edge != "top" && edge != "bottom" && edge != "left" && edge != "right") {
                return err_resp("Invalid dock edge");
            }
            RulesConfig updated;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cfg.rules.hud_dock_edge = edge;
                cfg.rules.hud_pos_x = -1;
                cfg.rules.hud_pos_y = -1;
                updated = cfg.rules;
            }
            save_rules_config(cfg.root, updated);
            tray.set_dock_edge(edge);
            push_hud_state_now();
            return ok_resp({{"hud_dock_edge", edge}, {"rules", updated}});
        }

        if (cmd == "retrain_ml") {
            bool busy = false;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                busy = retrain_in_progress;
            }
            if (busy) return ok_resp({{"started", false}, {"message", "Retrain already in progress"}});
            trigger_retrain_async();
            return ok_resp({{"started", true}, {"message", "Retrain started in background"}});
        }

        if (cmd == "update_rules") {
            RulesConfig cur;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cur = cfg.rules;
            }
            nlohmann::json merged = cur;
            if (payload.is_object()) {
                merge_json_non_null(merged, payload);
            }
            RulesConfig rules = merged.get<RulesConfig>();
            rules.auto_calibrated = true;
            rules.ai_emergency_ram_free_gb = std::clamp(rules.ai_emergency_ram_free_gb, 0.4, 2.0);
            rules.ai_emergency_ram_sustain_sec = std::clamp(rules.ai_emergency_ram_sustain_sec, 2, 30);
            rules.poll_interval_normal_ms = std::clamp(rules.poll_interval_normal_ms, 250, 10000);
            rules.poll_interval_shed_ms = std::clamp(rules.poll_interval_shed_ms, 1000, 30000);
            rules.self_shed_gpu_sustain_sec = std::clamp(rules.self_shed_gpu_sustain_sec, 1, 60);
            rules.self_shed_hysteresis_sec = std::clamp(rules.self_shed_hysteresis_sec, 3, 120);
            rules.thermal_sustain_sec = std::clamp(rules.thermal_sustain_sec, 2, 60);
            rules.proposal_timeout_sec = std::clamp(rules.proposal_timeout_sec, 10, 600);
            // Preserve daemon-owned HUD dock geometry and onboarding state
            rules.hud_dock_edge = cur.hud_dock_edge;
            rules.hud_pos_x = cur.hud_pos_x;
            rules.hud_pos_y = cur.hud_pos_y;
            rules.onboarding_done = cur.onboarding_done;
            if (!payload.contains("osd")) {
                rules.osd = cur.osd;
            } else {
                sanitize_osd_config(rules.osd);
            }
            save_rules_config(cfg.root, rules);
            record_rules_stamp();
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cfg.rules = rules;
            }
            safety->update_timeout_sec(rules.proposal_timeout_sec);
            push_hud_state_now();
            return ok_resp({{"rules", rules}});
        }

        if (cmd == "calibrate_rules") {
            RulesConfig base;
            double ram_total = 0.0;
            double vram_total = 0.0;
            int64_t ts_ms = 0;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                base = cfg.rules;
                ram_total = telemetry.ram_total_gb;
                vram_total = telemetry.rtx_vram_total_mb;
                ts_ms = telemetry.timestamp_ms;
            }
            if (ts_ms == 0) {
                MEMORYSTATUSEX ms{};
                ms.dwLength = sizeof(ms);
                if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys > 0) {
                    ram_total = static_cast<double>(ms.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
                }
            }
            RulesConfig updated = calibrate_rules_for_hardware(base, ram_total, vram_total);
            save_rules_config(cfg.root, updated);
            record_rules_stamp();
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cfg.rules = updated;
            }
            safety->update_timeout_sec(updated.proposal_timeout_sec);
            push_hud_state_now();
            return ok_resp({{"rules", updated}});
        }

        if (cmd == "query_extras") {
            nlohmann::json data = nlohmann::json::object();
            std::vector<std::string> inc = {"gpu_prefs", "startup_apps", "services", "ai_profiles"};
            if (payload.contains("include") && payload["include"].is_array()) {
                inc = payload["include"].get<std::vector<std::string>>();
            }
            ControllerContext tmp_ctx;
            tmp_ctx.allowlist = cfg.allowlist;
            tmp_ctx.is_user_pinned = [this](const std::string& exe) { return profiler->is_user_pinned(exe); };
            AiProfilesConfig ai_cfg_copy;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                ai_cfg_copy = cfg.ai_profiles;
            }
            for (const auto& k : inc) {
                if (k == "gpu_prefs") data["gpu_prefs"] = list_gpu_preferences(tmp_ctx);
                else if (k == "startup_apps") data["startup_apps"] = list_hkcu_startup_apps();
                else if (k == "services") data["services"] = query_allowlisted_services(cfg.allowlist);
                else if (k == "ai_profiles") data["ai_profiles"] = ai_cfg_copy;
            }
            return ok_resp(std::move(data));
        }

        if (cmd == "save_ai_profiles") {
            AiProfilesConfig cur_ai;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cur_ai = cfg.ai_profiles;
            }
            nlohmann::json merged = cur_ai;
            if (payload.is_object()) {
                merge_json_non_null(merged, payload);
            }
            AiProfilesConfig updated = merged.get<AiProfilesConfig>();
            if (!save_ai_profiles_config(cfg.root, updated)) {
                return err_resp("Failed to save config/ai_profiles.local.json");
            }
            record_ai_profiles_stamp();
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cfg.ai_profiles = updated;
            }
            update_configured_ai_stop_names(collect_configured_ai_stop_names(updated));
            push_hud_state_now();
            return ok_resp({{"ai_profiles", updated}});
        }

        if (cmd == "prepare_for_ai") {
            nlohmann::json params = payload.is_object() ? payload : nlohmann::json::object();
            const std::string report_tag = win::generate_id("prep");
            params["_report_tag"] = report_tag;
            const std::string reason = json_param(params, "reason", "Adaptive AI RAM prep");
            ActionResult res = submit_action({"memory", "prepare_for_ai", "", params, "user", reason});
            nlohmann::json report = take_ai_prep_report(report_tag);
            if (!report.is_object() || report.empty()) {
                report = {{"ok", res.ok}, {"message", res.message}};
            } else {
                report["ok"] = res.ok;
                if (report.value("message", "").empty()) report["message"] = res.message;
            }

            std::string req_mode = trim_ascii_ws(json_param(params, "set_mode", ""));
            if (!req_mode.empty()) {
                std::string m_low = win::to_lower_ascii(req_mode);
                if (m_low == "auto" || m_low == "gaming" || m_low == "ai_coding" || m_low == "eco" || m_low == "manual_pause") {
                    set_mode(operating_mode_from_string(m_low));
                    report["mode_applied"] = m_low;
                }
            }

            std::string req_power = trim_ascii_ws(json_param(params, "set_power_plan", ""));
            if (!req_power.empty()) {
                std::string p_low = win::to_lower_ascii(req_power);
                bool on_batt = false;
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    on_batt = telemetry.has_battery && telemetry.on_battery;
                }
                if (p_low == "high_perf" && on_batt) {
                    report["power_skipped"] = "on_battery";
                } else if (p_low == "high_perf" || p_low == "balanced" || p_low == "power_saver") {
                    ActionResult pr = submit_action({"power", "set_plan", p_low, {{"plan", p_low}}, "user", "AI prep power plan"});
                    report["power_applied"] = pr.ok ? p_low : "";
                }
            }
            return ok_resp(std::move(report));
        }

        if (cmd == "trigger_ai_classify") {
            std::string exe = json_param(payload, "exe_path", "");
            if (exe.empty()) return err_resp("Missing exe_path");
            AiProfilesConfig ai_cfg;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                ai_cfg = cfg.ai_profiles;
            }
            if (!is_ai_classifier_ready(ai_cfg)) {
                return ok_resp({{"started", false}, {"message", "AI Classifier is not enabled or configured (Tab 3 -> GPU & Local AI -> Cài đặt AI)"}});
            }
            if (ai_bridge->is_busy()) {
                return ok_resp({{"started", false}, {"message", "On-demand AI classifier is busy"}});
            }
            trigger_spark_classify_async(exe);
            return ok_resp({{"started", true}, {"message", "On-demand AI classify started"}});
        }

        if (cmd == "storage_scan_start") {
            StorageScanRequest sreq;
            if (payload.is_object()) {
                try { sreq = payload.get<StorageScanRequest>(); } catch (...) {}
            }
            bool started = storage_scanner.start_scan(sreq);
            return ok_resp({{"started", started}, {"message", started ? "Storage scan started" : "A storage scan or search is already running"}});
        }

        if (cmd == "storage_search") {
            StorageSearchRequest sreq;
            if (payload.is_object()) {
                try { sreq = payload.get<StorageSearchRequest>(); } catch (...) {}
            }
            bool started = storage_scanner.start_search(sreq);
            return ok_resp({{"started", started}, {"message", started ? "Storage search started" : "A storage scan or search is already running"}});
        }

        if (cmd == "storage_scan_status") {
            StorageScanStatus st = storage_scanner.get_status();
            nlohmann::json data = st;
            // Ensure framed response fits comfortably under kMaxFrameBytes (524288)
            constexpr size_t kSafeStorageBytes = 470000;
            if (data.dump().size() > kSafeStorageBytes) {
                while (st.candidates.size() > 50 && data.dump().size() > kSafeStorageBytes) {
                    st.candidates.resize(st.candidates.size() / 2);
                    data["candidates"] = st.candidates;
                }
                while (st.duplicates.size() > 20 && data.dump().size() > kSafeStorageBytes) {
                    st.duplicates.resize(st.duplicates.size() / 2);
                    data["duplicates"] = st.duplicates;
                }
            }
            return ok_resp(std::move(data));
        }

        if (cmd == "storage_scan_cancel") {
            storage_scanner.cancel();
            return ok_resp({{"cancelled", true}});
        }

        if (cmd == "storage_ai_analyze") {
            AiProfilesConfig ai_cfg;
            std::string s_rules, s_grammar;
            TelemetrySnapshot snap_copy;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                ai_cfg = cfg.ai_profiles;
                s_rules = cfg.storage_ai_rules_md;
                s_grammar = cfg.storage_grammar_gbnf;
                snap_copy = telemetry;
            }
            if (!is_ai_classifier_ready(ai_cfg)) {
                return ok_resp({{"started", false}, {"message", "AI Classifier is not enabled or configured (Tab 3 -> GPU & Local AI -> Cài đặt AI)"}});
            }
            if (ai_bridge->is_busy()) {
                return ok_resp({{"started", false}, {"message", "On-demand AI classifier is busy"}});
            }
            StorageScanStatus st = storage_scanner.get_status();
            if (st.candidates.empty()) {
                return ok_resp({{"started", false}, {"message", "No scan candidates to analyze"}});
            }
            auto cands = st.candidates;
            storage_scanner.set_ai_busy(true);
            spawn_bg_job([this, cands = std::move(cands), ai_cfg, s_rules, s_grammar, snap_copy]() {
                std::vector<StorageAiAdvice> advice;
                std::string msg;
                bool ok = ai_bridge->analyze_storage_candidates(cands, ai_cfg, s_rules, s_grammar, advice, msg, &snap_copy);
                if (ok && !advice.empty()) {
                    storage_scanner.apply_ai_advice(advice);
                }
                storage_scanner.set_status_message(msg);
                storage_scanner.set_ai_busy(false);
                tray.show_notification("Control Local Storage AI", msg);
            });
            return ok_resp({{"started", true}, {"message", "On-demand AI storage advisor started"}});
        }

        if (cmd == "set_autostart") {
            bool enabled = json_param(payload, "enabled", false);
            win::set_autostart_enabled(enabled);
            bool actual = win::is_autostart_enabled();
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                autostart_enabled = actual;
            }
            push_hud_state_now();
            return ok_resp({{"autostart_enabled", actual}});
        }

        if (cmd == "install_elevated_task") {
            if (win::is_elevated_task_installed()) {
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    elevated_task_installed = true;
                }
                push_hud_state_now();
                return ok_resp({{"started", true}, {"message", "Admin task is already installed"}});
            }
            bool started = win::launch_self_elevated_arg(L"--install-task");
            return ok_resp({
                {"started", started},
                {"message", started ? "UAC prompt launched to install ControlLocalElevated" : "Failed to launch UAC prompt"}
            });
        }

        if (cmd == "open_permissions_dialog") {
            tray.open_permissions_dialog();
            return ok_resp({{"opened", true}});
        }

        if (cmd == "uninstall_app") {
            bool purge = json_param(payload, "purge_data", false);
            bool started = launch_uninstaller(true, purge);
            return ok_resp({
                {"started", started},
                {"message", started ? "Uninstaller launched" : "Failed to launch uninstaller"}
            });
        }

        if (cmd == "toggle_fps_overlay") {
            std::optional<bool> explicit_vis;
            if (payload.contains("visible") && payload["visible"].is_boolean()) {
                explicit_vis = payload["visible"].get<bool>();
            }
            toggle_fps_overlay(explicit_vis);
            bool vis = false, prev = false, sup = false;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                compute_osd_flags_locked(win::now_epoch_ms(), vis, prev, sup);
            }
            return ok_resp({{"fps_osd_visible", vis}});
        }

        if (cmd == "update_osd_config") {
            OsdConfig cur_osd;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cur_osd = cfg.rules.osd;
            }
            nlohmann::json merged = cur_osd;
            if (payload.is_object()) {
                merge_json_non_null(merged, payload);
            }
            OsdConfig osd = cur_osd;
            try { osd = merged.get<OsdConfig>(); } catch (...) {}
            apply_osd_config(osd);
            RulesConfig cur_rules;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                cur_rules = cfg.rules;
            }
            return ok_resp({{"rules", cur_rules}, {"osd", cur_rules.osd}});
        }

        if (cmd == "preview_osd") {
            int dur = json_param(payload, "duration_sec", 10);
            trigger_osd_preview(dur);
            return ok_resp({{"preview_active", dur > 0}, {"duration_sec", std::clamp(dur, 0, 60)}});
        }

        if (cmd == "reset_fps_stats") {
            fps_metrics.reset_session();
            push_hud_state_now();
            return ok_resp({{"ok", true}});
        }

        if (cmd == "toggle_fps_drag_unlock") {
            bool next = payload.contains("unlocked") && payload["unlocked"].is_boolean()
                            ? payload["unlocked"].get<bool>()
                            : !fps_osd_drag_unlocked.load();
            fps_osd_drag_unlocked.store(next);
            if (next) {
                fps_manual_override_set.store(true);
                fps_manual_override_show.store(true);
            }
            push_hud_state_now();
            return ok_resp({{"fps_osd_drag_unlocked", next}});
        }

        return err_resp("Unknown IPC command: " + cmd);
    }

    void telemetry_loop() {
        NvmlTelemetry nvml;
        nvml.init();
        WinTelemetry wt;
        wt.init();

        std::unordered_map<uint32_t, double> pid_vram;
        std::vector<ProcessInfo> cached_procs;
        int64_t startup_ms = win::now_epoch_ms();
        bool did_initial_trim = false;
        int64_t prev_tick_ms = startup_ms;

        while (!stop_flag.load()) {
            int64_t now = win::now_epoch_ms();
            double elapsed_mins = static_cast<double>(std::max<int64_t>(0, now - prev_tick_ms)) / 60000.0;
            elapsed_mins = std::min(elapsed_mins, 0.25);
            prev_tick_ms = now;

            int64_t last_ipc = ipc_server.last_client_activity_ms();
            bool ui_active = (last_ipc > 0 && (now - last_ipc) < 10000);

            RulesConfig rules;
            OperatingMode mode;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                rules = cfg.rules;
                mode = active_mode;
            }

            TelemetrySnapshot snap;
            nvml.poll(snap, pid_vram);
            double dual_ref = (rules.ram_is_flex_dual && rules.ram_dual_channel_limit_gb > 1.0)
                                  ? rules.ram_dual_channel_limit_gb
                                  : rules.ram_warn_gb;
            wt.poll_system(snap, dual_ref, ui_active);

            // First-run hardware auto-calibration once real RAM/VRAM are sampled
            if (!rules.auto_calibrated && snap.ram_total_gb > 1.0) {
                RulesConfig calibrated = calibrate_rules_for_hardware(rules, snap.ram_total_gb, snap.rtx_vram_total_mb);
                save_rules_config(cfg.root, calibrated);
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    cfg.rules = calibrated;
                }
                rules = calibrated;
                double cal_ref = (rules.ram_is_flex_dual && rules.ram_dual_channel_limit_gb > 1.0)
                                     ? rules.ram_dual_channel_limit_gb
                                     : rules.ram_warn_gb;
                snap.ram_dual_channel_ok = (snap.ram_used_gb <= cal_ref);
                safety->update_timeout_sec(rules.proposal_timeout_sec);
            }

            std::string active_ai_model;
            snap.ai_managed_running = is_managed_ai_running(&active_ai_model);
            snap.ai_external_running = is_external_ai_running();
            snap.ai_running = snap.ai_managed_running || snap.ai_external_running;
            if (snap.ai_managed_running) {
                snap.ai_active_model = active_ai_model.empty() ? "managed" : active_ai_model;
            } else if (snap.ai_external_running) {
                snap.ai_active_model = "external";
            } else {
                snap.ai_active_model.clear();
            }
            snap.ai_idle_mins = get_local_ai_idle_mins();

            if (!snap.fg_exe_path.empty()) {
                snap.fg_app_class = fg_app_class_from_string(profiler->get_category(snap.fg_exe_path));
            }

            // Feed foreground metadata & ETW stats into GameActivityDetector for zero-overhead auto-morph
            fps_metrics.set_foreground_hint(snap.fg_pid, snap.fg_name);
            FpsTelemetry fps_snap = fps_metrics.snapshot(now);
            double fg_vram_mb = 0.0;
            int fg_gpu_pref = 0;
            if (snap.fg_pid != 0) {
                if (auto vit = pid_vram.find(snap.fg_pid); vit != pid_vram.end()) {
                    fg_vram_mb = vit->second;
                }
                for (const auto& p : cached_procs) {
                    if (p.pid == snap.fg_pid) {
                        if (fg_vram_mb <= 0.0) fg_vram_mb = p.vram_mb;
                        fg_gpu_pref = p.gpu_pref;
                        break;
                    }
                }
            }
            GameDetectInput gdi;
            gdi.now_ms = now;
            gdi.mode = mode;
            gdi.fg_pid = snap.fg_pid;
            gdi.fg_name = snap.fg_name;
            gdi.fg_category = snap.fg_exe_path.empty() ? "unknown" : profiler->get_category(snap.fg_exe_path);
            gdi.is_fullscreen = snap.is_fullscreen;
            gdi.is_exclusive_fullscreen = snap.is_exclusive_fullscreen;
            gdi.nvml_available = snap.nvml_available;
            gdi.rtx_gpu_util_pct = snap.rtx_gpu_util_pct;
            gdi.fg_vram_mb = fg_vram_mb;
            gdi.fg_gpu_pref = fg_gpu_pref;
            uint32_t tracked_pid = game_detector.tracked_game_pid();
            gdi.tracked_game_alive = (tracked_pid == 0) ? true : win::is_process_running(tracked_pid);
            gdi.exit_sustain_ms = static_cast<int64_t>(std::clamp(rules.osd.exit_delay_sec, 1, 8)) * 1000LL;
            gdi.etw_fg_active = (fps_snap.active && fps_snap.target_pid == snap.fg_pid && fps_snap.fps >= 10.0);
            bool in_game = game_detector.update(gdi);
            bool exited_game_process = game_detector.last_update_exited_process();

            if (exited_game_process && rules.osd.auto_reset_gaming_mode_on_exit && mode == OperatingMode::Gaming) {
                set_mode(OperatingMode::Auto);
                mode = OperatingMode::Auto;
            }

            bool osd_vis = false;
            bool osd_prev = false;
            bool osd_sup = false;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                if (in_game != last_game_detected) {
                    last_game_detected = in_game;
                    fps_manual_override_set.store(false);
                }
                compute_osd_flags_locked(now, osd_vis, osd_prev, osd_sup);
                fps_osd_visible_now = osd_vis;
                fps_osd_preview_now = osd_prev;
                fps_osd_suppress_bar = osd_sup;
            }
            bool want_etw = (osd_vis && !osd_prev) || (in_game && rules.osd.enabled);
            sync_etw_async(want_etw);
            fps_snap.etw_running = fps_etw.is_running();
            fps_snap.needs_etw_permission = fps_etw.needs_permission();
            fps_snap.game_detected = in_game;
            snap.fps = std::move(fps_snap);

            int proc_interval = self_shed_active.load() ? rules.poll_interval_shed_ms : (ui_active ? 2000 : 5000);
            if (last_proc_poll_ms == 0 || (now - last_proc_poll_ms) >= proc_interval) {
                last_proc_poll_ms = now;
                cached_procs = wt.poll_processes(snap, pid_vram, 100);
                const auto gpu_prefs = win::load_all_user_gpu_prefs();
                for (auto& p : cached_procs) {
                    p.is_system_protected = safety->is_protected_process(p.pid, p.exe_path, snap.fg_pid, snap.fg_exe_path, false);
                    p.user_pinned = !p.exe_path.empty() && profiler->is_user_pinned(p.exe_path);
                    p.category = p.exe_path.empty() ? "unknown" : profiler->get_category(p.exe_path);
                    p.bg_policy = p.exe_path.empty() ? "keep_alive" : profiler->get_bg_policy(p.exe_path);
                    if (p.exe_path.empty()) {
                        p.gpu_pref = 0;
                    } else {
                        auto it = gpu_prefs.find(win::canonical_path(p.exe_path));
                        p.gpu_pref = (it != gpu_prefs.end()) ? it->second : 0;
                    }
                }
                profiler->observe_processes(cached_procs, snap, elapsed_mins);
            }

            // Attribute NVML per-PID VRAM between Local AI and contending non-AI apps.
            double ai_vram_mb = 0.0;
            double non_ai_vram_mb = 0.0;
            double max_contending_vram_mb = 0.0;
            double fg_non_ai_vram_mb = 0.0;
            std::unordered_map<uint32_t, std::string> proc_exe_map;
            std::unordered_map<uint32_t, std::string> proc_cat_map;
            proc_exe_map.reserve(cached_procs.size());
            proc_cat_map.reserve(cached_procs.size());
            for (const auto& p : cached_procs) {
                proc_exe_map.emplace(p.pid, !p.exe_path.empty() ? p.exe_path : p.name);
                proc_cat_map.emplace(p.pid, p.category);
            }
            for (const auto& [vpid, vmb] : pid_vram) {
                if (vpid <= 4 || vmb <= 0.0) continue;
                std::string exe_ref;
                if (auto it = proc_exe_map.find(vpid); it != proc_exe_map.end()) {
                    exe_ref = it->second;
                } else {
                    win::query_process_image_path(vpid, exe_ref);
                }
                if (is_local_ai_process(vpid, exe_ref)) {
                    ai_vram_mb += vmb;
                } else if (!is_shell_or_self_proc(exe_ref)) {
                    non_ai_vram_mb += vmb;
                    std::string cat;
                    if (auto cit = proc_cat_map.find(vpid); cit != proc_cat_map.end()) {
                        cat = cit->second;
                    } else if (!exe_ref.empty()) {
                        cat = profiler->get_category(exe_ref);
                    }
                    if (!is_non_contending_desktop_app(exe_ref, cat)) {
                        max_contending_vram_mb = std::max(max_contending_vram_mb, vmb);
                        if (vpid != 0 && vpid == snap.fg_pid) {
                            fg_non_ai_vram_mb += vmb;
                        }
                    }
                }
            }
            snap.ai_vram_mb = ai_vram_mb;
            snap.non_ai_vram_mb = non_ai_vram_mb;
            const bool creative_fg_contending = (snap.fg_app_class == 2 && fg_non_ai_vram_mb >= 512.0);
            const bool heavy_single_3d_contending = (max_contending_vram_mb >= 768.0);
            snap.non_ai_gpu_contending = in_game ||
                                         (snap.is_fullscreen && snap.fg_app_class == 1) ||
                                         creative_fg_contending ||
                                         heavy_single_3d_contending;

            // Aggregate unknown heavy apps and background heavy RAM
            int unk_heavy = 0;
            std::string candidate_unk_exe;
            double bg_heavy_mb = 0.0;
            for (const auto& p : cached_procs) {
                const std::string& p_ref = p.exe_path.empty() ? p.name : p.exe_path;
                const std::string bname = win::basename_lower(p_ref);
                const bool is_local_ai = is_local_ai_process(p.pid, p_ref);
                const bool is_self = (bname == "controllocal.exe" || bname == "cl_ui.exe" || bname == "cl_daemon.exe");
                if (!p.is_system_protected && !p.user_pinned && !is_local_ai && !is_self && p.category == "unknown" &&
                    (p.ram_mb > 350.0 || p.vram_mb > 250.0)) {
                    ++unk_heavy;
                    if (candidate_unk_exe.empty() && !p.exe_path.empty()) candidate_unk_exe = p.exe_path;
                }
                if (!p.is_system_protected && !is_local_ai && !p.is_foreground && p.category != "game" && p.ram_mb > 150.0) {
                    bg_heavy_mb += p.ram_mb;
                }
            }
            snap.unknown_heavy_count = unk_heavy;
            snap.bg_heavy_ram_gb = bg_heavy_mb / 1024.0;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                snap.bg_group_paused = bg_group_paused;
            }

            // Publish fresh foreground/process state before dispatching any rule or shed actions.
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                telemetry = snap;
                top_processes = cached_procs;
            }

            // Reset sustain timers in paused/AI-coding modes so returning to Auto never fires instantly.
            if (mode == OperatingMode::ManualPause || mode == OperatingMode::AiCoding) {
                gpu_high_since_ms = 0;
                ai_oom_since_ms = 0;
                ml_shed_since_ms = 0;
                if (mode == OperatingMode::ManualPause) {
                    thermal_high_since_ms = 0;
                }
            }

            // Run Tiny-ML Gatekeeper (mask our own on-demand Spark classifier GPU burst).
            const bool spark_busy = ai_bridge->is_busy();
            const bool ai_gpu_active = snap.ai_running || spark_busy;
            auto feats = TinyGatekeeper::extract_features(snap, mode);
            if (spark_busy && !snap.non_ai_gpu_contending) {
                feats[6] = 0.0;
            }
            MlDecision dec = ml.predict(feats);
            dec.spark_busy = spark_busy;

            // Pre-shed emergency RAM mitigation while Local AI is active
            if (mode != OperatingMode::ManualPause && mode != OperatingMode::AiCoding &&
                snap.ai_running && snap.ram_free_gb < rules.ai_emergency_ram_free_gb) {
                if (ai_oom_since_ms == 0) ai_oom_since_ms = now;
                if ((now - last_auto_trim_ms) > 30000) {
                    last_auto_trim_ms = now;
                    submit_action({"memory", "trim_background_apps", "", {{"min_mb", rules.bg_trim_min_mb}}, "rule", "AI emergency RAM trim"});
                }
                if ((now - last_ai_oom_warn_ms) >= 60000) {
                    last_ai_oom_warn_ms = now;
                    tray.show_notification("Control Local RAM Warning",
                                           "Free RAM is critically low while Local AI is running. Trimmed non-AI background apps.");
                }
            } else {
                ai_oom_since_ms = 0;
            }

            // Hysteresis evaluation for SELF_SHED
            const bool game_shed = in_game || (snap.is_fullscreen && snap.fg_app_class == 1);
            const bool ram_shed = snap.ai_running
                                      ? (ai_oom_since_ms > 0 &&
                                         (now - ai_oom_since_ms) >= std::max(1, rules.ai_emergency_ram_sustain_sec) * 1000LL)
                                      : (snap.ram_free_gb < rules.self_shed_ram_free_gb);
            if (mode != OperatingMode::ManualPause && mode != OperatingMode::AiCoding &&
                (snap.rtx_gpu_util_pct > rules.self_shed_gpu_util_pct) &&
                (!ai_gpu_active || snap.non_ai_gpu_contending)) {
                if (gpu_high_since_ms == 0) gpu_high_since_ms = now;
            } else {
                gpu_high_since_ms = 0;
            }
            const bool gpu_sustained = gpu_high_since_ms > 0 &&
                                       (now - gpu_high_since_ms) >= rules.self_shed_gpu_sustain_sec * 1000LL;

            if (mode != OperatingMode::ManualPause &&
                snap.nvml_available && snap.ai_running && snap.rtx_temp_c >= rules.thermal_warn_c) {
                if (thermal_high_since_ms == 0) thermal_high_since_ms = now;
            } else {
                thermal_high_since_ms = 0;
            }
            const bool thermal_sustained = thermal_high_since_ms > 0 &&
                                           (now - thermal_high_since_ms) >= rules.thermal_sustain_sec * 1000LL;

            // Thermal alert fires independently of SELF_SHED (rate-limited every 30s)
            if (mode != OperatingMode::ManualPause && thermal_sustained && (now - last_thermal_alert_ms) >= 30000) {
                last_thermal_alert_ms = now;
                submit_action({"thermal", "thermal_protect", "", nlohmann::json::object(), "rule", "dGPU thermal threshold sustained"});
            }

            const bool thermal_only_no_stop = (snap.nvml_available && snap.ai_running &&
                                               snap.rtx_temp_c >= rules.thermal_warn_c &&
                                               !rules.thermal_auto_stop_ai && !game_shed && !ram_shed && !gpu_sustained);
            const bool ml_shed_raw = (mode != OperatingMode::ManualPause && mode != OperatingMode::AiCoding) &&
                                     (dec.predicted_class == MlClass::SelfShed) &&
                                     (dec.probabilities[3] >= 0.80) &&
                                     (!ai_gpu_active || snap.non_ai_gpu_contending || ram_shed) &&
                                     !thermal_only_no_stop;
            if (ml_shed_raw) {
                if (ml_shed_since_ms == 0) ml_shed_since_ms = now;
            } else {
                ml_shed_since_ms = 0;
            }
            const bool ml_shed = ml_shed_raw && (game_shed || ram_shed || gpu_sustained || (now - ml_shed_since_ms) >= 3000LL);
            const bool auto_shed_allowed = (mode != OperatingMode::ManualPause && mode != OperatingMode::AiCoding);
            const bool trigger_shed = auto_shed_allowed &&
                                      (game_shed || ram_shed || gpu_sustained || (thermal_sustained && rules.thermal_auto_stop_ai) || ml_shed);
            if (trigger_shed) {
                shed_clear_since_ms = 0;
                // Only preempt managed Local AI; never kill external user sessions automatically.
                if (snap.ai_managed_running) {
                    submit_action({"local_ai", "stop_ai", "", nlohmann::json::object(), "tiny_ml", "SELF_SHED instant preempt"});
                }
                if (!self_shed_active.exchange(true)) {
                    // Cancel any active storage scan/search immediately on SELF_SHED
                    storage_scanner.cancel();
                    // Close UI gracefully ONLY if an IPC client connected previously and has been idle > 30s
                    if (last_ipc > 0 && (now - last_ipc) > 30000) {
                        close_ui_gracefully();
                    }
                    // Self-trim working set
                    EmptyWorkingSet(GetCurrentProcess());
                }
            } else if (self_shed_active.load()) {
                if (shed_clear_since_ms == 0) shed_clear_since_ms = now;
                int64_t cooldown_left = rules.self_shed_hysteresis_sec - (now - shed_clear_since_ms) / 1000;
                dec.self_shed_cooldown_sec = std::max<int64_t>(0, cooldown_left);
                if (cooldown_left <= 0) {
                    self_shed_active.store(false);
                    shed_clear_since_ms = 0;
                }
            }
            const bool shed_now = self_shed_active.load();
            dec.self_shed_active = shed_now;

            // Rule actions (only when not ManualPause and not self-shedding)
            if (mode != OperatingMode::ManualPause && !shed_now) {
                if (snap.ai_managed_running && rules.ai_stop_on_battery && snap.on_battery) {
                    submit_action({"local_ai", "stop_ai", "", nlohmann::json::object(), "rule", "Switched to battery"});
                } else if (snap.ai_managed_running && snap.ai_idle_mins >= rules.ai_auto_idle_mins) {
                    submit_action({"local_ai", "stop_ai", "", nlohmann::json::object(), "rule", "AI idle timeout reached"});
                }
                bool ram_rule_trigger = (rules.auto_trim_bg_on_ram_critical && snap.ram_used_gb >= rules.ram_critical_gb) ||
                                        (dec.predicted_class == MlClass::RuleAction && snap.ram_used_gb >= rules.ram_warn_gb);
                if (ram_rule_trigger && (now - last_auto_trim_ms) > 30000) {
                    last_auto_trim_ms = now;
                    submit_action({"memory", "trim_background_apps", "", {{"min_mb", rules.bg_trim_min_mb}}, "rule", "RAM/Tiny-ML rule trim"});
                    for (const auto& p : cached_procs) {
                        if (is_local_ai_process(p.pid, p.exe_path.empty() ? p.name : p.exe_path)) continue;
                        if (p.bg_policy == "eco_trim" && !p.is_system_protected && !p.is_foreground && !p.is_eco_qos && p.ram_mb >= rules.bg_trim_min_mb) {
                            submit_action({"bg_apps", "set_eco_qos", p.exe_path, {{"pid", p.pid}, {"enabled", true}}, "tiny_ml", "EcoQoS for eco_trim app"});
                        }
                    }
                }
                // Automatic Spark wake only when classifier is fully configured & ready and headroom gates hold
                bool classifier_ready = false;
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    classifier_ready = is_ai_classifier_ready(cfg.ai_profiles);
                }
                if (classifier_ready &&
                    dec.predicted_class == MlClass::WakeAiClassify &&
                    !snap.ai_running &&
                    !candidate_unk_exe.empty() &&
                    snap.ram_free_gb > rules.wake_ai_min_ram_free_gb &&
                    snap.rtx_vram_free_mb > rules.wake_ai_min_vram_free_mb &&
                    !snap.is_fullscreen && !snap.on_battery &&
                    !ai_bridge->is_busy() &&
                    (now - last_spark_ms) > 120000) {
                    last_spark_ms = now;
                    trigger_spark_classify_async(candidate_unk_exe);
                }
            }

            // Log state transition samples passively only in Auto mode (skip during Spark bursts).
            if (!spark_busy && mode == OperatingMode::Auto && dec.predicted_class != last_logged_class) {
                last_logged_class = dec.predicted_class;
                TinyGatekeeper::log_telemetry_sample(csv_path, feats, dec.predicted_class, 1.0);
            }

            safety->prune_expired_proposals();
            storage_scanner.maybe_purge_idle_cache(30);

            if (last_profile_save_ms == 0 || (now - last_profile_save_ms) > 60000) {
                last_profile_save_ms = now;
                profiler->save();
            }
            if (last_task_check_ms == 0 || (now - last_task_check_ms) > 5000) {
                last_task_check_ms = now;
                bool installed = win::is_elevated_task_installed();
                bool auto_on = win::is_autostart_enabled();
                {
                    std::lock_guard<std::mutex> lk(state_mtx);
                    elevated_task_installed = installed;
                    autostart_enabled = auto_on;
                }
                maybe_hot_reload_configs();
            }

            size_t pending_n = safety->list_pending().size();
            bool cur_task_ok = false;
            bool cur_auto_ok = false;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                telemetry = snap;
                top_processes = cached_procs;
                ml_decision = dec;
                cur_task_ok = elevated_task_installed;
                cur_auto_ok = autostart_enabled;
            }

            HudState hs;
            hs.telemetry = snap;
            hs.mode = mode;
            hs.self_shed = shed_now;
            hs.pending_count = pending_n;
            hs.bg_paused = snap.bg_group_paused;
            hs.hud_visible = tray.is_hud_visible();
            hs.auto_hide_fullscreen = rules.hud_auto_hide_fullscreen;
            hs.ram_warn_gb = rules.ram_warn_gb;
            hs.ram_critical_gb = rules.ram_critical_gb;
            hs.thermal_warn_c = rules.thermal_warn_c;
            hs.ram_is_flex_dual = rules.ram_is_flex_dual;
            hs.ram_dual_channel_limit_gb = rules.ram_dual_channel_limit_gb;
            hs.autostart_enabled = cur_auto_ok;
            hs.elevated_installed = cur_task_ok;
            hs.osd = rules.osd;
            hs.fps_osd_visible = osd_vis;
            hs.fps_osd_preview = osd_prev;
            hs.fps_osd_drag_unlocked = fps_osd_drag_unlocked.load();
            hs.suppressed_by_gaming_osd = osd_sup;
            {
                std::lock_guard<std::mutex> lk(state_mtx);
                hs.ai_configured = is_local_ai_configured(cfg.ai_profiles, snap);
            }
            tray.update_state(hs);

            if (!did_initial_trim && (now - startup_ms) >= 3000) {
                did_initial_trim = true;
                EmptyWorkingSet(GetCurrentProcess());
            }

            int sleep_ms = std::max(250, shed_now ? rules.poll_interval_shed_ms : rules.poll_interval_normal_ms);
            const uint32_t sleep_tracked_pid = game_detector.tracked_game_pid();
            const uint32_t sleep_fg_pid = snap.fg_pid;
            const bool watch_exit = (shed_now && sleep_ms >= 2000) || (sleep_tracked_pid != 0);
            for (int slept = 0; slept < sleep_ms && !stop_flag.load(); slept += 100) {
                Sleep(100);
                if (watch_exit && ((slept + 100) % 1000 == 0)) {
                    if (sleep_tracked_pid != 0 && !win::is_process_running(sleep_tracked_pid)) {
                        break;
                    }
                    if (shed_now) {
                        HWND fgw = GetForegroundWindow();
                        DWORD cur_fg_pid = 0;
                        if (fgw) GetWindowThreadProcessId(fgw, &cur_fg_pid);
                        if (cur_fg_pid != sleep_fg_pid) {
                            break;
                        }
                    }
                }
            }
        }
    }
};

} // namespace

int cl::run_daemon_main(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\ControlLocalDaemonSingleton");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        // If user double-clicked ControlLocal.exe while daemon is already running, open/focus Dashboard
        std::string cl_lower = lpCmdLine ? cl::win::to_lower_ascii(cl::win::wide_to_utf8(lpCmdLine)) : std::string();
        if (cl_lower.find("--daemon") == std::string::npos && cl_lower.find("--autostart") == std::string::npos) {
            return cl::run_ui_main(hInstance, hPrevInstance, lpCmdLine, nCmdShow);
        }
        return 0;
    }

    DaemonApp app;
    int exit_code = 0;
    if (app.init()) {
        exit_code = app.tray.run_message_loop();
        app.shutdown();
    } else {
        exit_code = 1;
    }

    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return exit_code;
}
