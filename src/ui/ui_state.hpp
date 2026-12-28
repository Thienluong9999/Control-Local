#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "common/ipc.hpp"
#include "common/types.hpp"

namespace cl::ui {

inline constexpr size_t kHistoryCap = 120;

struct HistoryRing {
    std::array<float, kHistoryCap> data{};
    size_t head = 0;
    size_t count = 0;

    void push(float v) {
        data[head] = v;
        head = (head + 1) % kHistoryCap;
        if (count < kHistoryCap) ++count;
    }

    void copy_ordered(std::array<float, kHistoryCap>& out) const {
        if (count < kHistoryCap) {
            for (size_t i = 0; i < count; ++i) out[i] = data[i];
            for (size_t i = count; i < kHistoryCap; ++i) out[i] = 0.0f;
            return;
        }
        for (size_t i = 0; i < kHistoryCap; ++i) {
            out[i] = data[(head + i) % kHistoryCap];
        }
    }
};

struct IpcCommand {
    std::string cmd;
    nlohmann::json payload = nlohmann::json::object();
    std::string label;
};

struct ToastMessage {
    std::string text;
    bool ok = true;
    int64_t expire_ms = 0;
};

struct GameScanState {
    bool open = false;
    std::vector<std::string> results;
    std::vector<uint8_t> selected;
    std::string last_dir;
};

struct UiSnapshotData {
    bool connected = false;
    int64_t last_update_ms = 0;
    std::string last_error;

    TelemetrySnapshot telemetry;
    std::vector<ProcessInfo> top_processes;
    std::vector<PendingProposal> pending_approvals;
    OperatingMode active_mode = OperatingMode::Auto;
    MlDecision ml_decision;
    MlStats ml_stats;
    std::vector<AppProfile> app_profiles;
    std::vector<AuditEntry> audit_recent;
    RulesConfig rules;
    uint64_t rules_sync_version = 0;
    bool hud_visible = false;
    bool fps_osd_visible = false;
    bool fps_osd_preview = false;
    bool fps_osd_drag_unlocked = false;
    bool elevated_task_installed = false;
    bool autostart_enabled = false;

    std::vector<GpuPrefEntry> gpu_prefs;
    std::vector<StartupAppEntry> startup_apps;
    std::vector<ServiceStatus> services;
    AiProfilesConfig ai_profiles;
    StorageScanStatus storage_status;

    HistoryRing cpu_hist;
    HistoryRing cpu_temp_hist;
    HistoryRing ram_hist;
    HistoryRing rtx_temp_hist;
    HistoryRing rtx_power_hist;
    HistoryRing rtx_vram_hist;
    HistoryRing igpu_hist;
};

namespace colors {
    inline const ImVec4 BgDark       = ImVec4(0.08f, 0.10f, 0.14f, 1.00f);
    inline const ImVec4 BgPanel      = ImVec4(0.11f, 0.14f, 0.19f, 1.00f);
    inline const ImVec4 BgCard       = ImVec4(0.14f, 0.17f, 0.23f, 1.00f);
    inline const ImVec4 Border       = ImVec4(0.22f, 0.27f, 0.36f, 1.00f);
    inline const ImVec4 TextPrimary  = ImVec4(0.92f, 0.94f, 0.98f, 1.00f);
    inline const ImVec4 TextMuted    = ImVec4(0.58f, 0.64f, 0.74f, 1.00f);

    inline const ImVec4 Green        = ImVec4(0.20f, 0.78f, 0.45f, 1.00f);
    inline const ImVec4 Yellow       = ImVec4(0.96f, 0.74f, 0.18f, 1.00f);
    inline const ImVec4 Red          = ImVec4(0.92f, 0.30f, 0.30f, 1.00f);
    inline const ImVec4 Purple       = ImVec4(0.66f, 0.46f, 0.98f, 1.00f);
    inline const ImVec4 Orange       = ImVec4(0.96f, 0.54f, 0.18f, 1.00f);
    inline const ImVec4 Cyan         = ImVec4(0.26f, 0.74f, 0.94f, 1.00f);
    inline const ImVec4 Gray         = ImVec4(0.45f, 0.50f, 0.58f, 1.00f);
}

inline int64_t ui_now_ms() {
    auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

inline ImVec4 ram_color(double used_gb, const RulesConfig& rules) {
    double warn = rules.ram_warn_gb > 0.5 ? rules.ram_warn_gb : 15.0;
    double crit = rules.ram_critical_gb > warn ? rules.ram_critical_gb : (warn + 3.0);
    if (used_gb < warn) return colors::Green;
    if (used_gb < crit) return colors::Yellow;
    return colors::Red;
}

inline ImVec4 cpu_temp_color(double c) {
    if (c >= 85.0) return colors::Red;
    if (c >= 75.0) return colors::Yellow;
    return colors::Cyan;
}

inline const char* gpu_pref_label(int pref) {
    if (pref == 1) return "iGPU";
    if (pref == 2) return "dGPU";
    return "Mặc định";
}

inline const char* mode_label_vi(OperatingMode m) {
    return cl::mode_display_name(m);
}

inline const char* bg_policy_label_vi(const std::string& p) {
    if (p == "eco_trim") return "EcoQoS + Trim";
    if (p == "pause_on_heavy") return "Tạm đóng khi Gaming/AI";
    return "Giữ luôn (Pin)";
}

inline std::string format_time_hhmmss(int64_t epoch_ms) {
    if (epoch_ms <= 0) return "--:--:--";
    std::time_t t = static_cast<std::time_t>(epoch_ms / 1000);
    std::tm tm_local{};
    localtime_s(&tm_local, &t);
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tm_local);
    return buf;
}

inline std::string short_basename(const std::string& path) {
    size_t pos = path.find_last_of("\\/");
    return (pos == std::string::npos) ? path : path.substr(pos + 1);
}

inline void draw_badge(const char* text, const ImVec4& color) {
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

class UiState {
public:
    UiState() = default;
    ~UiState() { stop(); }

    UiState(const UiState&) = delete;
    UiState& operator=(const UiState&) = delete;

    void start() {
        if (running_.exchange(true)) return;
        worker_ = std::thread([this]() { worker_loop(); });
    }

    void stop() {
        if (!running_.exchange(false)) return;
        cv_.notify_all();
        first_snap_cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    void set_notify_hwnd(void* hwnd) {
        std::lock_guard<std::mutex> lk(data_mtx_);
        notify_hwnd_ = hwnd;
    }

    bool wait_first_snapshot(int timeout_ms = 180) {
        std::unique_lock<std::mutex> lk(data_mtx_);
        return first_snap_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), [this]() {
            return has_first_snap_ || !running_.load();
        });
    }

    void enqueue(const std::string& cmd, const nlohmann::json& payload = nlohmann::json::object(),
                 const std::string& label = "") {
        {
            std::lock_guard<std::mutex> lk(cmd_mtx_);
            cmd_queue_.push_back(IpcCommand{cmd, payload, label});
        }
        cv_.notify_one();
    }

    // Mutator runs under data_mtx_ against the latest ai_profiles (never call UiState methods inside mutator).
    // Refuses to save before initial query_extras loads ai_profiles so empty startup defaults cannot wipe local config.
    template <typename Fn>
    bool enqueue_ai_profiles_update(Fn&& mutator, const std::string& label = "save_ai_profiles",
                                    bool* out_not_loaded = nullptr) {
        if (out_not_loaded) *out_not_loaded = false;
        AiProfilesConfig updated;
        bool not_loaded = false;
        {
            std::lock_guard<std::mutex> lk(data_mtx_);
            if (!has_ai_profiles_loaded_) {
                not_loaded = true;
            } else {
                updated = data_.ai_profiles;
                if (!mutator(updated)) return false;
                data_.ai_profiles = updated;
                ++pending_ai_saves_;
                publish_locked();
            }
        }
        if (not_loaded) {
            if (out_not_loaded) *out_not_loaded = true;
            request_extras_refresh();
            push_toast("Đang đồng bộ cấu hình AI từ dịch vụ nền — thử lại sau giây lát", false);
            return false;
        }
        post_wake();
        enqueue("save_ai_profiles", nlohmann::json(updated), label);
        return true;
    }

    void request_extras_refresh() {
        refresh_extras_now_.store(true);
        cv_.notify_one();
    }

    void set_storage_tab_active(bool active) {
        bool prev = storage_tab_active_.exchange(active);
        if (active && !prev) {
            refresh_storage_now_.store(true);
            cv_.notify_one();
        }
    }

    void request_storage_refresh() {
        refresh_storage_now_.store(true);
        cv_.notify_one();
    }

    void enqueue_action(const std::string& controller, const std::string& action,
                        const std::string& target, const nlohmann::json& params = nlohmann::json::object(),
                        const std::string& reason = "UI user action") {
        ActionRequest req;
        req.controller = controller;
        req.action = action;
        req.target = target;
        req.params = params.is_null() ? nlohmann::json::object() : params;
        req.origin = "user";
        req.reason = reason;
        enqueue("execute_action", req, controller + "/" + action);
    }

    void push_toast(const std::string& text, bool ok = true, int duration_ms = 4000) {
        {
            std::lock_guard<std::mutex> lk(data_mtx_);
            toast_.text = text;
            toast_.ok = ok;
            toast_.expire_ms = ui_now_ms() + duration_ms;
        }
        post_wake();
    }

    ToastMessage get_toast() {
        std::lock_guard<std::mutex> lk(data_mtx_);
        return toast_;
    }

    std::shared_ptr<const UiSnapshotData> snapshot() const {
        std::lock_guard<std::mutex> lk(data_mtx_);
        return published_snap_;
    }

    UiSnapshotData copy_snapshot() const {
        return *snapshot();
    }

    GameScanState copy_game_scan() {
        std::lock_guard<std::mutex> lk(data_mtx_);
        return game_scan_;
    }

    void set_game_scan_selected(size_t idx, bool val) {
        std::lock_guard<std::mutex> lk(data_mtx_);
        if (idx < game_scan_.selected.size()) game_scan_.selected[idx] = val ? 1u : 0u;
    }

    void close_game_scan() {
        std::lock_guard<std::mutex> lk(data_mtx_);
        game_scan_.open = false;
    }

private:
    static constexpr UINT kMsgUiWake = WM_APP + 10;

    void publish_locked() {
        published_snap_ = std::make_shared<UiSnapshotData>(data_);
    }

    void post_wake() const {
        HWND hw = nullptr;
        {
            std::lock_guard<std::mutex> lk(data_mtx_);
            hw = static_cast<HWND>(notify_hwnd_);
        }
        if (hw) {
            PostMessageW(hw, kMsgUiWake, 0, 0);
        }
    }

    void parse_snapshot(const nlohmann::json& d) {
        try {
            {
                std::lock_guard<std::mutex> lk(data_mtx_);
                data_.connected = true;
                data_.last_update_ms = ui_now_ms();
                data_.last_error.clear();

                if (auto it = d.find("telemetry"); it != d.end() && it->is_object()) {
                    it->get_to(data_.telemetry);
                    data_.cpu_hist.push(static_cast<float>(data_.telemetry.cpu_pct));
                    data_.cpu_temp_hist.push(static_cast<float>(data_.telemetry.cpu_temp_c));
                    data_.ram_hist.push(static_cast<float>(data_.telemetry.ram_used_gb));
                    data_.rtx_temp_hist.push(static_cast<float>(data_.telemetry.rtx_temp_c));
                    data_.rtx_power_hist.push(static_cast<float>(data_.telemetry.rtx_power_w));
                    data_.rtx_vram_hist.push(static_cast<float>(data_.telemetry.rtx_vram_used_mb));
                    data_.igpu_hist.push(static_cast<float>(data_.telemetry.igpu_util_pct));
                }
                if (auto it = d.find("top_processes"); it != d.end() && it->is_array()) {
                    data_.top_processes = it->get<std::vector<ProcessInfo>>();
                }
                if (auto it = d.find("pending_approvals"); it != d.end() && it->is_array()) {
                    data_.pending_approvals = it->get<std::vector<PendingProposal>>();
                }
                if (auto it = d.find("active_mode"); it != d.end()) {
                    it->get_to(data_.active_mode);
                }
                if (auto it = d.find("ml_decision"); it != d.end() && it->is_object()) {
                    it->get_to(data_.ml_decision);
                }
                if (auto it = d.find("ml_stats"); it != d.end() && it->is_object()) {
                    it->get_to(data_.ml_stats);
                }
                if (auto it = d.find("app_profiles"); it != d.end() && it->is_array()) {
                    data_.app_profiles = it->get<std::vector<AppProfile>>();
                }
                if (auto it = d.find("audit_recent"); it != d.end() && it->is_array()) {
                    data_.audit_recent = it->get<std::vector<AuditEntry>>();
                }
                if (auto it = d.find("rules"); it != d.end() && it->is_object()) {
                    it->get_to(data_.rules);
                }
                if (auto it = d.find("hud_visible"); it != d.end() && it->is_boolean()) {
                    data_.hud_visible = it->get<bool>();
                }
                if (auto it = d.find("fps_osd_visible"); it != d.end() && it->is_boolean()) {
                    data_.fps_osd_visible = it->get<bool>();
                }
                if (auto it = d.find("fps_osd_preview"); it != d.end() && it->is_boolean()) {
                    data_.fps_osd_preview = it->get<bool>();
                }
                if (auto it = d.find("fps_osd_drag_unlocked"); it != d.end() && it->is_boolean()) {
                    data_.fps_osd_drag_unlocked = it->get<bool>();
                }
                if (auto it = d.find("elevated_task_installed"); it != d.end() && it->is_boolean()) {
                    data_.elevated_task_installed = it->get<bool>();
                }
                if (auto it = d.find("autostart_enabled"); it != d.end() && it->is_boolean()) {
                    data_.autostart_enabled = it->get<bool>();
                }
                has_first_snap_ = true;
                publish_locked();
            }
            first_snap_cv_.notify_all();
            post_wake();
        } catch (const std::exception& e) {
            push_toast(std::string("Lỗi parse snapshot: ") + e.what(), false);
        }
    }

    void parse_extras(const nlohmann::json& d) {
        try {
            {
                std::lock_guard<std::mutex> lk(data_mtx_);
                if (auto it = d.find("gpu_prefs"); it != d.end() && it->is_array()) {
                    data_.gpu_prefs = it->get<std::vector<GpuPrefEntry>>();
                }
                if (auto it = d.find("startup_apps"); it != d.end() && it->is_array()) {
                    data_.startup_apps = it->get<std::vector<StartupAppEntry>>();
                }
                if (auto it = d.find("services"); it != d.end() && it->is_array()) {
                    data_.services = it->get<std::vector<ServiceStatus>>();
                }
                if (auto it = d.find("ai_profiles"); it != d.end() && it->is_object()) {
                    has_ai_profiles_loaded_ = true;
                    if (pending_ai_saves_ == 0) {
                        it->get_to(data_.ai_profiles);
                    }
                }
                publish_locked();
            }
            post_wake();
        } catch (const std::exception& e) {
            push_toast(std::string("Lỗi parse extras: ") + e.what(), false);
        }
    }

    void handle_command_response(const IpcCommand& c, const nlohmann::json& resp) {
        bool save_accounted = false;
        try {
            bool ipc_ok = resp.value("ok", false);
            if (!ipc_ok) {
                if (c.cmd == "save_ai_profiles") {
                    save_accounted = true;
                    {
                        std::lock_guard<std::mutex> lk(data_mtx_);
                        if (pending_ai_saves_ > 0) --pending_ai_saves_;
                    }
                    refresh_extras_now_.store(true);
                }
                std::string err = resp.value("error", "Lỗi IPC");
                push_toast(c.label + ": " + err, false);
                return;
            }
            const auto data = resp.value("data", nlohmann::json::object());

            if (c.cmd == "execute_action") {
                ActionResult res = data.get<ActionResult>();
                if (c.label == "gpu/scan_game_dir" && res.ok) {
                    try {
                        auto arr = nlohmann::json::parse(res.message);
                        if (arr.is_array()) {
                            {
                                std::lock_guard<std::mutex> lk(data_mtx_);
                                game_scan_.results = arr.get<std::vector<std::string>>();
                                game_scan_.selected.assign(game_scan_.results.size(), 1u);
                                game_scan_.last_dir = c.payload.value("target", "");
                                game_scan_.open = true;
                                toast_.text = "Tìm thấy " + std::to_string(game_scan_.results.size()) + " file .exe";
                                toast_.ok = true;
                                toast_.expire_ms = ui_now_ms() + 4000;
                            }
                            post_wake();
                            return;
                        }
                    } catch (...) {}
                }
                std::string msg = res.message.empty() ? (res.ok ? "Thành công" : "Thất bại") : res.message;
                push_toast(msg, res.ok);
                refresh_extras_now_.store(true);
                return;
            }

            if (c.cmd == "set_mode") {
                OperatingMode m = operating_mode_from_string(c.payload.value("mode", "auto"));
                push_toast(std::string("Đã chuyển chế độ: ") + cl::mode_display_name(m), true);
                return;
            }
            if (c.cmd == "approve_proposal") {
                ActionResult res = data.get<ActionResult>();
                push_toast(res.message.empty() ? "Đã duyệt đề xuất" : res.message, res.ok);
                refresh_extras_now_.store(true);
                return;
            }
            if (c.cmd == "reject_proposal") {
                push_toast("Đã từ chối đề xuất", data.value("ok", false));
                return;
            }
            if (c.cmd == "rollback_action") {
                ActionResult res = data.get<ActionResult>();
                push_toast(res.message.empty() ? "Đã hoàn tác (rollback)" : res.message, res.ok);
                refresh_extras_now_.store(true);
                return;
            }
            if (c.cmd == "pin_app") {
                push_toast("Đã ghim (User Pin) ứng dụng", true);
                refresh_extras_now_.store(true);
                return;
            }
            if (c.cmd == "unpin_app") {
                push_toast("Đã bỏ ghim ứng dụng", data.value("ok", false));
                refresh_extras_now_.store(true);
                return;
            }
            if (c.cmd == "toggle_hud") {
                bool vis = data.value("hud_visible", false);
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    data_.hud_visible = vis;
                    publish_locked();
                }
                push_toast(vis ? "Đã hiện Mini Hardware Bar" : "Đã ẩn Mini Hardware Bar", true);
                return;
            }
            if (c.cmd == "set_hud_dock") {
                std::string edge = data.value("hud_dock_edge", c.payload.value("edge", "top"));
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    if (auto it = data.find("rules"); it != data.end() && it->is_object()) {
                        it->get_to(data_.rules);
                    } else {
                        data_.rules.hud_dock_edge = edge;
                        data_.rules.hud_pos_x = -1;
                        data_.rules.hud_pos_y = -1;
                    }
                    ++data_.rules_sync_version;
                    publish_locked();
                }
                push_toast("Đã ghim Mini Bar: " + edge, true, 2000);
                return;
            }
            if (c.cmd == "toggle_fps_overlay") {
                bool vis = data.value("fps_osd_visible", false);
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    data_.fps_osd_visible = vis;
                    publish_locked();
                }
                push_toast(vis ? "Đã bật Gaming OSD" : "Đã tắt Gaming OSD", true);
                return;
            }
            if (c.cmd == "update_osd_config") {
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    if (auto it = data.find("rules"); it != data.end() && it->is_object()) {
                        it->get_to(data_.rules);
                    } else if (auto it2 = data.find("osd"); it2 != data.end() && it2->is_object()) {
                        it2->get_to(data_.rules.osd);
                    }
                    ++data_.rules_sync_version;
                    publish_locked();
                }
                push_toast("Đã cập nhật Gaming OSD", true, 1800);
                return;
            }
            if (c.cmd == "preview_osd") {
                bool act = data.value("preview_active", false);
                int dur = data.value("duration_sec", 10);
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    data_.fps_osd_preview = act;
                    publish_locked();
                }
                push_toast(act ? ("Đang xem trước Gaming OSD (" + std::to_string(dur) + "s)") : "Đã tắt xem trước OSD", true, 2500);
                return;
            }
            if (c.cmd == "reset_fps_stats") {
                push_toast("Đã đặt lại Average & 1% Low FPS", true, 2200);
                return;
            }
            if (c.cmd == "toggle_fps_drag_unlock") {
                bool unl = data.value("fps_osd_drag_unlocked", false);
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    data_.fps_osd_drag_unlocked = unl;
                    if (unl) data_.fps_osd_visible = true;
                    publish_locked();
                }
                push_toast(unl ? "Đã mở khóa kéo thả OSD (thả chuột để khóa lại)" : "Đã khóa xuyên chuột OSD", true, 3000);
                return;
            }
            if (c.cmd == "set_autostart") {
                bool en = data.value("autostart_enabled", false);
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    data_.autostart_enabled = en;
                    publish_locked();
                }
                push_toast(en ? "Đã bật tự khởi động cùng Windows" : "Đã tắt tự khởi động cùng Windows", true);
                return;
            }
            if (c.cmd == "install_elevated_task") {
                bool ok = data.value("started", false);
                std::string msg = data.value("message", ok ? "Đã mở hộp thoại cấp quyền Admin (UAC)" : "Không thể mở UAC để cài Elevated Task");
                push_toast(msg, ok);
                return;
            }
            if (c.cmd == "uninstall_app") {
                bool ok = data.value("started", false);
                std::string msg = data.value("message", ok ? "Đã khởi chạy trình gỡ cài đặt Control Local" : "Không thể khởi chạy gỡ cài đặt");
                push_toast(msg, ok);
                return;
            }
            if (c.cmd == "open_permissions_dialog") {
                push_toast("Đã mở hộp thoại Thiết lập quyền", true);
                return;
            }
            if (c.cmd == "retrain_ml" || c.cmd == "trigger_ai_classify") {
                push_toast(data.value("message", "Đã gửi lệnh"), data.value("started", true));
                return;
            }
            if (c.cmd == "calibrate_rules") {
                if (auto it = data.find("rules"); it != data.end() && it->is_object()) {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    it->get_to(data_.rules);
                    ++data_.rules_sync_version;
                    publish_locked();
                }
                push_toast("Đã tự cân chỉnh ngưỡng theo cấu hình máy", true);
                return;
            }
            if (c.cmd == "update_rules") {
                if (auto it = data.find("rules"); it != data.end() && it->is_object()) {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    it->get_to(data_.rules);
                    ++data_.rules_sync_version;
                    publish_locked();
                }
                push_toast("Đã lưu cài đặt", true);
                return;
            }
            if (c.cmd == "save_ai_profiles") {
                save_accounted = true;
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    if (pending_ai_saves_ > 0) --pending_ai_saves_;
                    if (pending_ai_saves_ == 0) {
                        if (auto it = data.find("ai_profiles"); it != data.end() && it->is_object()) {
                            it->get_to(data_.ai_profiles);
                            has_ai_profiles_loaded_ = true;
                            publish_locked();
                        }
                    }
                }
                push_toast("Đã lưu cấu hình Local AI & Extensions", true);
                refresh_extras_now_.store(true);
                return;
            }
            if (c.cmd == "storage_scan_start" || c.cmd == "storage_search" || c.cmd == "storage_ai_analyze") {
                push_toast(data.value("message", "Đã gửi yêu cầu quét"), data.value("started", true));
                refresh_storage_now_.store(true);
                return;
            }
            if (c.cmd == "storage_scan_cancel") {
                push_toast("Đã hủy tác vụ quét/tìm kiếm", true);
                refresh_storage_now_.store(true);
                return;
            }
        } catch (const std::exception& e) {
            if (c.cmd == "save_ai_profiles" && !save_accounted) {
                {
                    std::lock_guard<std::mutex> lk(data_mtx_);
                    if (pending_ai_saves_ > 0) --pending_ai_saves_;
                }
                refresh_extras_now_.store(true);
            }
            push_toast(std::string("Lỗi phản hồi ") + c.label + ": " + e.what(), false);
        }
    }

    void worker_loop() {
        ipc::IpcClient client;
        int64_t next_snap_ms = 0;
        int64_t next_extras_ms = 0;
        int64_t next_storage_ms = 0;

        while (running_.load()) {
            // Drain command queue first for snappy UX
            std::deque<IpcCommand> pending;
            {
                std::lock_guard<std::mutex> lk(cmd_mtx_);
                pending.swap(cmd_queue_);
            }
            bool had_cmd = !pending.empty();
            while (!pending.empty() && running_.load()) {
                IpcCommand c = std::move(pending.front());
                pending.pop_front();
                auto resp = client.send_request(c.cmd, c.payload, 3500);
                handle_command_response(c, resp);
            }
            if (had_cmd) {
                next_snap_ms = 0;
            }

            int64_t now = ui_now_ms();
            if (now >= next_snap_ms) {
                auto resp = client.send_request("get_snapshot", nlohmann::json::object(), 1200);
                if (resp.value("ok", false)) {
                    parse_snapshot(resp.value("data", nlohmann::json::object()));
                    next_snap_ms = ui_now_ms() + 1000;
                } else {
                    std::string err = resp.value("error", "Mất kết nối với dịch vụ nền ControlLocal.exe");
                    bool changed = false;
                    {
                        std::lock_guard<std::mutex> lk(data_mtx_);
                        if (data_.connected || data_.last_error != err) {
                            data_.connected = false;
                            data_.last_error = std::move(err);
                            publish_locked();
                            changed = true;
                        }
                    }
                    if (changed) post_wake();
                    next_snap_ms = ui_now_ms() + 1500;
                }
            }

            if (refresh_extras_now_.exchange(false) || now >= next_extras_ms) {
                nlohmann::json inc = {{"include", nlohmann::json::array({"gpu_prefs", "startup_apps", "services", "ai_profiles"})}};
                auto resp = client.send_request("query_extras", inc, 2000);
                if (resp.value("ok", false)) {
                    parse_extras(resp.value("data", nlohmann::json::object()));
                    next_extras_ms = ui_now_ms() + 5000;
                } else {
                    next_extras_ms = ui_now_ms() + 1000;
                }
            }

            bool storage_active = storage_tab_active_.load();
            bool storage_busy = false;
            {
                std::lock_guard<std::mutex> lk(data_mtx_);
                storage_busy = data_.storage_status.running || data_.storage_status.ai_busy;
            }
            if (refresh_storage_now_.exchange(false) ||
                ((storage_active || storage_busy) && now >= next_storage_ms)) {
                auto resp = client.send_request("storage_scan_status", nlohmann::json::object(), 1500);
                if (resp.value("ok", false)) {
                    try {
                        StorageScanStatus st = resp.value("data", nlohmann::json::object()).get<StorageScanStatus>();
                        {
                            std::lock_guard<std::mutex> lk(data_mtx_);
                            data_.storage_status = std::move(st);
                            storage_busy = data_.storage_status.running || data_.storage_status.ai_busy;
                            publish_locked();
                        }
                        post_wake();
                    } catch (...) {}
                }
                next_storage_ms = ui_now_ms() + (storage_busy ? 450 : 2500);
            }

            std::unique_lock<std::mutex> ulk(cmd_mtx_);
            cv_.wait_for(ulk, std::chrono::milliseconds(100), [this]() {
                return !running_.load() || !cmd_queue_.empty() || refresh_extras_now_.load() || refresh_storage_now_.load();
            });
        }
    }

    std::atomic<bool> running_{false};
    std::atomic<bool> refresh_extras_now_{true};
    std::atomic<bool> storage_tab_active_{false};
    std::atomic<bool> refresh_storage_now_{false};
    std::thread worker_;

    std::mutex cmd_mtx_;
    std::condition_variable cv_;
    std::deque<IpcCommand> cmd_queue_;

    mutable std::mutex data_mtx_;
    std::condition_variable first_snap_cv_;
    bool has_first_snap_ = false;
    bool has_ai_profiles_loaded_ = false;
    uint64_t pending_ai_saves_ = 0;
    void* notify_hwnd_ = nullptr;
    UiSnapshotData data_;
    std::shared_ptr<const UiSnapshotData> published_snap_ = std::make_shared<UiSnapshotData>();
    ToastMessage toast_;
    GameScanState game_scan_;
};

// Shared Win32 dialog helper (delay-loaded UI only)
std::string pick_folder_dialog_win(const wchar_t* title = L"Chọn thư mục");

// Panel render functions
void render_panel_monitor(UiState& state, const UiSnapshotData& snap);
void render_panel_apps(UiState& state, const UiSnapshotData& snap);
void render_startup_subtab(UiState& state, const UiSnapshotData& snap);
void render_panel_hardware_ai(UiState& state, const UiSnapshotData& snap);
void render_panel_storage(UiState& state, const UiSnapshotData& snap);
void render_panel_settings(UiState& state, const UiSnapshotData& snap, int& subtab_req, std::string& settings_section_req);
void render_approvals_subtab(UiState& state, const UiSnapshotData& snap);

} // namespace cl::ui
