#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "common/types.hpp"

namespace cl {

struct FpsOverlayData {
    TelemetrySnapshot telemetry;
    OsdConfig osd;
    double ram_warn_gb = 15.5;
    double ram_critical_gb = 20.5;
    double thermal_warn_c = 83.0;
    bool visible = false;
    bool preview_mode = false;
    bool drag_unlocked = false;
};

struct FpsOverlayCallbacks {
    std::function<void(int x, int y)> on_custom_position_saved;
    std::function<void(bool unlocked)> on_drag_lock_changed;
    std::function<FpsTelemetry(int64_t now_ms)> on_sample_fps;
};

class FpsOverlay {
public:
    FpsOverlay() = default;
    ~FpsOverlay();

    FpsOverlay(const FpsOverlay&) = delete;
    FpsOverlay& operator=(const FpsOverlay&) = delete;

    bool init(void* hinstance, FpsOverlayCallbacks callbacks = {});
    void update(const FpsOverlayData& data);
    void hide();
    bool is_visible() const { return visible_; }
    bool is_drag_unlocked() const { return drag_unlocked_; }
    void set_drag_unlocked(bool unlocked);
    void force_repaint();

private:
    struct PaintKey {
        bool preview_mode = false;
        bool drag_unlocked = false;
        bool fps_active = false;
        bool etw_running = false;
        bool needs_etw_perm = false;
        std::string target_name;
        std::string api_tag;
        int fps_int = -1;
        int ft_tenths = -1;
        int avg_int = -1;
        int low1_int = -1;
        int low01_int = -1;
        size_t graph_hash = 0;

        bool nvml_available = false;
        int gpu_util = -1;
        int gpu_temp = -1;
        int gpu_vram_used_t = -1;
        int gpu_vram_total_t = -1;
        int gpu_pwr = -1;
        uint32_t gpu_clk = 0;

        int cpu_util = -1;
        bool cpu_temp_avail = false;
        int cpu_temp = -1;
        int cpu_ghz_h = -1;

        int ram_used_t = -1;
        int ram_total_t = -1;
        int ram_pct = -1;
        int ram_color_bucket = 0;
        bool gpu_hot = false;

        bool has_battery = false;
        bool on_battery = false;
        int battery_pct = -1;
        int time_minute = -1;

        OsdConfig osd;
        unsigned int dpi = 96;

        bool operator==(const PaintKey&) const = default;
    };

    static long long __stdcall wnd_proc(void* hwnd, unsigned int msg, unsigned long long wp, long long lp);

    bool ensure_dib(int w, int h);
    void release_dib();
    void ensure_fonts(unsigned int dpi);
    void release_fonts();
    void apply_click_through_style(bool click_through);
    void set_timer_active(bool active, unsigned int interval_ms = 250);
    void reposition_window(int w, int h, const OsdConfig& osd, bool force_move);
    FpsTelemetry resolve_display_fps(const FpsOverlayData& d) const;
    PaintKey compute_paint_key(const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi) const;
    void render_and_present(bool force_move);

    void render_card(int w, int h, const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi);
    void render_msi(int w, int h, const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi);
    void render_strip(int w, int h, const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi);
    void measure_card(const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi, int& out_w, int& out_h);
    void measure_msi(const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi, int& out_w, int& out_h);
    void measure_strip(const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi, int& out_w, int& out_h);

    void draw_text_aa(int x, int y, int max_w, int max_h, const wchar_t* text, void* font,
                      uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool strong_shadow, unsigned int flags = 0);
    int measure_text_w(const wchar_t* text, void* font) const;
    void draw_graph(int gx, int gy, int gw, int gh, const FpsTelemetry& fps,
                    const std::string& graph_mode, const std::string& theme,
                    bool show_ref_labels, bool strong_shadow, unsigned int dpi);
    void draw_rounded_bg(int w, int h, float radius, uint8_t bg_alpha, bool unlocked_border,
                         bool show_border, const std::string& theme);
    void draw_pill_bg(int x, int y, int pw, int ph, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                      uint8_t br, uint8_t bg, uint8_t bb, uint8_t ba);

    void* hinstance_ = nullptr;
    void* hwnd_ = nullptr;
    void* mem_dc_ = nullptr;
    void* dib_ = nullptr;
    uint32_t* dib_bits_ = nullptr;
    void* scratch_dc_ = nullptr;
    void* scratch_dib_ = nullptr;
    uint32_t* scratch_bits_ = nullptr;
    int dib_w_ = 0;
    int dib_h_ = 0;

    void* font_fps_ = nullptr;
    void* font_med_ = nullptr;
    void* font_sm_ = nullptr;
    void* font_xs_ = nullptr;
    unsigned int font_dpi_ = 0;

    FpsOverlayCallbacks cb_;
    FpsOverlayData data_;
    bool visible_ = false;
    bool timer_active_ = false;
    unsigned int timer_interval_ms_ = 0;
    bool drag_unlocked_ = false;
    bool dragging_ = false;
    int drag_start_x_ = 0;
    int drag_start_y_ = 0;
    int drag_win_x_ = 0;
    int drag_win_y_ = 0;
    int cur_x_ = 0;
    int cur_y_ = 0;
    bool has_paint_key_ = false;
    PaintKey last_paint_key_{};
};

} // namespace cl
