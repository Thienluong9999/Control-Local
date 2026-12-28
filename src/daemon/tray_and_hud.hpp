#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "common/types.hpp"
#include "daemon/fps_overlay.hpp"

namespace cl {

enum class HudDockEdge {
    Top,
    Bottom,
    Left,
    Right
};

HudDockEdge dock_edge_from_string(const std::string& s);
const char* dock_edge_to_string(HudDockEdge edge);

struct HudState {
    TelemetrySnapshot telemetry;
    OperatingMode mode = OperatingMode::Auto;
    bool self_shed = false;
    size_t pending_count = 0;
    bool bg_paused = false;
    bool hud_visible = true;
    bool auto_hide_fullscreen = true;
    double ram_warn_gb = 15.5;
    double ram_critical_gb = 20.5;
    double thermal_warn_c = 83.0;
    bool ram_is_flex_dual = false;
    double ram_dual_channel_limit_gb = 0.0;
    bool autostart_enabled = false;
    bool elevated_installed = false;
    bool suppressed_by_gaming_osd = false;
    OsdConfig osd;
    bool fps_osd_visible = false;
    bool fps_osd_preview = false;
    bool fps_osd_drag_unlocked = false;
    bool ai_configured = false;
};

struct TrayCallbacks {
    std::function<void(OperatingMode)> on_set_mode;
    std::function<void()> on_trim_ram;
    std::function<void()> on_stop_ai;
    std::function<void()> on_toggle_bg_pause;
    std::function<void()> on_open_ui;
    std::function<void()> on_open_approvals;
    std::function<void()> on_open_osd_settings;
    std::function<void()> on_start_game_mode;
    std::function<void()> on_start_ai_mode;
    std::function<void(const std::string& edge, int x, int y)> on_hud_dock_changed;
    std::function<void(bool enabled)> on_toggle_autostart;
    std::function<void()> on_install_elevated_task;
    std::function<void(bool apply_changes, bool enable_autostart, bool install_admin, bool mark_done)> on_permissions_applied;
    std::function<void()> on_uninstall;
    std::function<void()> on_quit;
    std::function<void()> on_toggle_fps_osd;
    std::function<void()> on_cycle_osd_layout;
    std::function<void()> on_toggle_osd_drag;
    std::function<void(bool unlocked)> on_osd_drag_lock_changed;
    std::function<void()> on_reset_fps_stats;
    std::function<void()> on_preview_osd;
    std::function<void(const OsdConfig&)> on_update_osd_config;
    std::function<FpsTelemetry(int64_t now_ms)> on_sample_fps;
};

class TrayAndHud {
public:
    TrayAndHud() = default;
    ~TrayAndHud();

    TrayAndHud(const TrayAndHud&) = delete;
    TrayAndHud& operator=(const TrayAndHud&) = delete;

    bool init(void* hinstance, TrayCallbacks callbacks,
              const std::string& initial_edge = "top",
              int initial_x = -1,
              int initial_y = -1);
    void update_state(const HudState& state);
    void set_hud_visible(bool visible);
    void set_dock_edge(const std::string& edge);
    void toggle_hud();
    bool is_hud_visible() const;
    void show_notification(const std::string& title, const std::string& text);
    void schedule_first_run_dialog();
    void open_permissions_dialog();

    // Run Win32 message loop (blocks until WM_QUIT)
    int run_message_loop();
    void request_quit();

private:
    struct HudPaintKey {
        OperatingMode mode = OperatingMode::Auto;
        bool self_shed = false;
        size_t pending_count = 0;
        bool bg_paused = false;
        bool nvml_available = false;
        bool cpu_temp_available = false;
        bool ram_is_flex_dual = false;
        bool ram_dual_ch = false;
        int ram_color_bucket = 0;
        bool gpu_hot = false;
        int cpu_pct = -1;
        int cpu_temp_c = -1;
        int ram_used_tenths = -1;
        int ram_total_tenths = -1;
        int ram_pct = -1;
        int rtx_temp_c = -1;
        int rtx_vram_used_mb = -1;
        int rtx_vram_total_mb = -1;
        int rtx_power_w = -1;
        bool trim_flashing = false;
        bool fps_active = false;
        int fps_int = -1;
        HudDockEdge edge = HudDockEdge::Top;

        bool operator==(const HudPaintKey&) const = default;
    };

    static long long __stdcall tray_wnd_proc(void* hwnd, unsigned int msg, unsigned long long wp, long long lp);
    static long long __stdcall hud_wnd_proc(void* hwnd, unsigned int msg, unsigned long long wp, long long lp);
    static long long __stdcall perms_wnd_proc(void* hwnd, unsigned int msg, unsigned long long wp, long long lp);

    void update_tray_icon();
    void show_tray_menu();
    void show_hud_context_menu();
    void show_permissions_dialog_ui(bool first_run);
    void handle_perms_dialog_result(bool apply_changes);
    void destroy_perms_fonts();
    void ensure_hud_fonts();
    void destroy_hud_fonts();
    HudPaintKey compute_hud_paint_key(const HudState& s) const;
    void paint_hud();
    void paint_hud_horizontal(void* mem_dc, int w, int h, const HudState& s, void* font);
    void paint_hud_vertical(void* mem_dc, int w, int h, const HudState& s, void* font, void* small_font);
    void handle_hud_click(int x, int y);
    void apply_dock_geometry(HudDockEdge edge, int preferred_x, int preferred_y, bool notify);
    void snap_hud_to_edge();
    void apply_hud_visibility();
    void apply_fps_overlay_state();
    int scale_px(int px) const;

    void* hinstance_ = nullptr;
    void* tray_hwnd_ = nullptr;
    void* hud_hwnd_ = nullptr;
    FpsOverlay fps_overlay_;
    void* current_icon_ = nullptr;
    void* hud_font_ = nullptr;
    void* hud_small_font_ = nullptr;
    unsigned int hud_font_dpi_ = 0;

    void* perms_hwnd_ = nullptr;
    void* perms_chk_autostart_ = nullptr;
    void* perms_chk_admin_ = nullptr;
    void* perms_font_title_ = nullptr;
    void* perms_font_body_ = nullptr;
    bool perms_first_run_ = false;
    bool perms_handled_ = false;

    TrayCallbacks cb_;

    mutable std::mutex mtx_;
    HudState state_;
    bool user_wants_hud_ = true;
    HudDockEdge dock_edge_ = HudDockEdge::Top;
    int hud_w_ = 960;
    int hud_h_ = 34;
    bool in_apply_geom_ = false;
    bool hud_hovered_ = false;
    bool hud_dragging_ = false;
    bool hud_drag_moved_ = false;
    int drag_start_x_ = 0;
    int drag_start_y_ = 0;
    int drag_win_x_ = 0;
    int drag_win_y_ = 0;
    int64_t trim_flash_until_ms_ = 0;
    bool has_hud_paint_key_ = false;
    HudPaintKey last_hud_paint_key_{};
    int last_icon_state_ = -1;
    std::wstring last_tray_tip_;
};

} // namespace cl
