#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "common/types.hpp"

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
};

struct TrayCallbacks {
    std::function<void(OperatingMode)> on_set_mode;
    std::function<void()> on_trim_ram;
    std::function<void()> on_stop_ai;
    std::function<void()> on_toggle_bg_pause;
    std::function<void()> on_open_ui;
    std::function<void()> on_open_approvals;
    std::function<void()> on_start_game_mode;
    std::function<void()> on_start_ai_mode;
    std::function<void(const std::string& edge, int x, int y)> on_hud_dock_changed;
    std::function<void()> on_quit;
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
    void toggle_hud();
    bool is_hud_visible() const;
    void show_notification(const std::string& title, const std::string& text);

    // Run Win32 message loop (blocks until WM_QUIT)
    int run_message_loop();
    void request_quit();

private:
    static long long __stdcall tray_wnd_proc(void* hwnd, unsigned int msg, unsigned long long wp, long long lp);
    static long long __stdcall hud_wnd_proc(void* hwnd, unsigned int msg, unsigned long long wp, long long lp);

    void update_tray_icon();
    void show_tray_menu();
    void show_hud_context_menu();
    void paint_hud();
    void paint_hud_horizontal(void* mem_dc, int w, int h, const HudState& s, void* font);
    void paint_hud_vertical(void* mem_dc, int w, int h, const HudState& s, void* font, void* small_font);
    void handle_hud_click(int x, int y);
    void apply_dock_geometry(HudDockEdge edge, int preferred_x, int preferred_y, bool notify);
    void snap_hud_to_edge();
    void apply_hud_visibility();
    int scale_px(int px) const;

    void* hinstance_ = nullptr;
    void* tray_hwnd_ = nullptr;
    void* hud_hwnd_ = nullptr;
    void* current_icon_ = nullptr;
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
    int last_icon_state_ = -1;
    std::wstring last_tray_tip_;
};

} // namespace cl
