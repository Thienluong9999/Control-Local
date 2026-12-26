#include "daemon/fps_overlay.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

namespace cl {

namespace {

constexpr wchar_t kFpsHudClass[] = L"ControlLocalFpsHud";
constexpr UINT_PTR kTimerRefresh = 4001;
constexpr int kScreenMarginPx = 10;

struct Rgba {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

struct ThemePalette {
    Rgba bg_top;
    Rgba bg_bot;
    Rgba border;
    Rgba label_gpu;
    Rgba label_cpu;
    Rgba label_ram;
    Rgba label_sys;
    Rgba label_fps;
    Rgba fps_high;
    Rgba fps_mid;
    Rgba fps_low;
    Rgba ft_fast;
    Rgba ft_mid;
    Rgba ft_slow;
    Rgba val_primary;
    Rgba val_muted;
    Rgba accent;
    Rgba warn;
    Rgba hot;
    Rgba separator;
};

const ThemePalette& theme_palette(const std::string& theme) {
    static const ThemePalette kModern{
        {18, 24, 34, 255}, {11, 15, 22, 255}, {255, 255, 255, 36},
        {196, 181, 253, 255}, {125, 211, 252, 255}, {134, 239, 172, 255},
        {251, 191, 36, 255}, {168, 182, 200, 255},
        {74, 222, 128, 255}, {250, 204, 21, 255}, {248, 113, 113, 255},
        {56, 189, 248, 255}, {250, 204, 21, 255}, {248, 113, 113, 255},
        {226, 232, 240, 255}, {148, 163, 184, 255}, {56, 189, 248, 255},
        {250, 204, 21, 255}, {248, 113, 113, 255}, {148, 163, 184, 130}
    };
    static const ThemePalette kMsiClassic{
        {16, 14, 12, 255}, {9, 8, 7, 255}, {255, 136, 0, 82},
        {255, 128, 0, 255}, {255, 128, 0, 255}, {255, 128, 0, 255},
        {255, 128, 0, 255}, {255, 128, 0, 255},
        {255, 224, 64, 255}, {255, 176, 40, 255}, {255, 80, 64, 255},
        {134, 239, 100, 255}, {255, 200, 48, 255}, {255, 80, 64, 255},
        {255, 240, 180, 255}, {220, 175, 115, 255}, {255, 140, 0, 255},
        {255, 210, 48, 255}, {255, 80, 64, 255}, {255, 140, 0, 140}
    };
    static const ThemePalette kNeon{
        {12, 16, 30, 255}, {18, 10, 28, 255}, {34, 211, 238, 92},
        {192, 132, 252, 255}, {34, 211, 238, 255}, {52, 211, 153, 255},
        {244, 114, 182, 255}, {34, 211, 238, 255},
        {52, 211, 153, 255}, {250, 204, 21, 255}, {251, 113, 133, 255},
        {34, 211, 238, 255}, {192, 132, 252, 255}, {251, 113, 133, 255},
        {240, 249, 255, 255}, {165, 180, 252, 255}, {34, 211, 238, 255},
        {250, 204, 21, 255}, {251, 113, 133, 255}, {192, 132, 252, 130}
    };
    static const ThemePalette kMono{
        {18, 18, 20, 255}, {10, 10, 12, 255}, {255, 255, 255, 56},
        {212, 212, 216, 255}, {212, 212, 216, 255}, {212, 212, 216, 255},
        {212, 212, 216, 255}, {212, 212, 216, 255},
        {250, 250, 250, 255}, {212, 212, 216, 255}, {161, 161, 170, 255},
        {244, 244, 245, 255}, {212, 212, 216, 255}, {161, 161, 170, 255},
        {250, 250, 250, 255}, {161, 161, 170, 255}, {228, 228, 231, 255},
        {228, 228, 231, 255}, {255, 255, 255, 255}, {161, 161, 170, 120}
    };
    if (theme == "msi_classic") return kMsiClassic;
    if (theme == "neon") return kNeon;
    if (theme == "mono") return kMono;
    return kModern;
}

unsigned int effective_dpi_for(unsigned int base_dpi, int scale_pct) {
    int clamped = std::clamp(scale_pct, 85, 140);
    return static_cast<unsigned int>(MulDiv(static_cast<int>(base_dpi), clamped, 100));
}

unsigned int refresh_interval_ms_for(int refresh_hz) {
    if (refresh_hz >= 8) return 125u;
    if (refresh_hz <= 2) return 500u;
    return 250u;
}

int normalize_graph_height_px(int px) {
    if (px <= 24) return 24;
    if (px >= 48) return 48;
    return 34;
}

int current_time_minute() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return static_cast<int>(st.wHour) * 60 + static_cast<int>(st.wMinute);
}

std::wstring format_local_time_hhmm() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%02u:%02u", st.wHour, st.wMinute);
    return buf;
}

using GetDpiForWindowFn = UINT(WINAPI*)(HWND);

UINT query_hwnd_dpi(HWND hwnd) {
    static GetDpiForWindowFn fn = []() -> GetDpiForWindowFn {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        if (!u32) u32 = LoadLibraryW(L"user32.dll");
        if (!u32) return nullptr;
        return reinterpret_cast<GetDpiForWindowFn>(
            reinterpret_cast<void*>(GetProcAddress(u32, "GetDpiForWindow")));
    }();
    if (fn && hwnd) {
        UINT dpi = fn(hwnd);
        if (dpi > 0) return dpi;
    }
    HDC hdc = GetDC(hwnd);
    if (hdc) {
        int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
        ReleaseDC(hwnd, hdc);
        if (dpi > 0) return static_cast<UINT>(dpi);
    }
    return 96;
}

int s_px(int px, unsigned int dpi) {
    return MulDiv(px, static_cast<int>(dpi), 96);
}

uint32_t pack_premul(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    if (r > a) r = a;
    if (g > a) g = a;
    if (b > a) b = a;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

// Source-over premultiplied blend keeping R,G,B <= A for UpdateLayeredWindow invariants.
void blend_pixel(uint32_t& dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa) {
    if (sa == 0) return;
    if (sa == 255) {
        dst = pack_premul(sr, sg, sb, 255);
        return;
    }
    uint32_t da = (dst >> 24) & 0xFFu;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;
    uint32_t inv = 255u - sa;
    uint32_t oa = sa + (da * inv + 127u) / 255u;
    uint32_t or_ = (static_cast<uint32_t>(sr) * sa + dr * inv + 127u) / 255u;
    uint32_t og = (static_cast<uint32_t>(sg) * sa + dg * inv + 127u) / 255u;
    uint32_t ob = (static_cast<uint32_t>(sb) * sa + db * inv + 127u) / 255u;
    dst = pack_premul(or_, og, ob, oa);
}

void put_aa_pixel(uint32_t* bits, int w, int h, int x, int y, Rgba col, float cov) {
    if (x < 0 || y < 0 || x >= w || y >= h || cov <= 0.0f) return;
    float clamped = (std::min)(1.0f, cov);
    uint8_t a = static_cast<uint8_t>(std::lround(col.a * clamped));
    if (a > 0) blend_pixel(bits[y * w + x], col.r, col.g, col.b, a);
}

// Xiaolin Wu anti-aliased line segment for smooth frametime/FPS curves.
void draw_wu_line(uint32_t* bits, int w, int h, float x0, float y0, float x1, float y1, Rgba col) {
    auto fpart = [](float v) { return v - std::floor(v); };
    auto rfpart = [](float v) { return 1.0f - (v - std::floor(v)); };

    bool steep = std::fabs(y1 - y0) > std::fabs(x1 - x0);
    if (steep) {
        std::swap(x0, y0);
        std::swap(x1, y1);
    }
    if (x0 > x1) {
        std::swap(x0, x1);
        std::swap(y0, y1);
    }
    float dx = x1 - x0;
    float dy = y1 - y0;
    float gradient = (dx < 1e-4f) ? 1.0f : (dy / dx);

    auto plot = [&](int px, int py, float cov) {
        if (steep) put_aa_pixel(bits, w, h, py, px, col, cov);
        else put_aa_pixel(bits, w, h, px, py, col, cov);
    };

    int xend = static_cast<int>(std::round(x0));
    float yend = y0 + gradient * (xend - x0);
    float xgap = rfpart(x0 + 0.5f);
    int xpxl1 = xend;
    int ypxl1 = static_cast<int>(std::floor(yend));
    plot(xpxl1, ypxl1, rfpart(yend) * xgap);
    plot(xpxl1, ypxl1 + 1, fpart(yend) * xgap);
    float intery = yend + gradient;

    xend = static_cast<int>(std::round(x1));
    yend = y1 + gradient * (xend - x1);
    xgap = fpart(x1 + 0.5f);
    int xpxl2 = xend;
    int ypxl2 = static_cast<int>(std::floor(yend));
    plot(xpxl2, ypxl2, rfpart(yend) * xgap);
    plot(xpxl2, ypxl2 + 1, fpart(yend) * xgap);

    for (int x = xpxl1 + 1; x < xpxl2; ++x) {
        int iy = static_cast<int>(std::floor(intery));
        plot(x, iy, rfpart(intery));
        plot(x, iy + 1, fpart(intery));
        intery += gradient;
    }
}

float rounded_rect_sdf(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float dx = std::fabs(px - cx) - (hx - r);
    float dy = std::fabs(py - cy) - (hy - r);
    float ox = (std::max)(dx, 0.0f);
    float oy = (std::max)(dy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + (std::min)((std::max)(dx, dy), 0.0f) - r;
}

Rgba fps_color(double fps, const ThemePalette& pal) {
    if (fps >= 60.0) return pal.fps_high;
    if (fps >= 30.0) return pal.fps_mid;
    return pal.fps_low;
}

Rgba frametime_color(double ms, const ThemePalette& pal) {
    if (ms > 33.3) return pal.ft_slow;
    if (ms > 16.7) return pal.ft_mid;
    return pal.ft_fast;
}

Rgba temp_color(double temp_c, double warn_c, const ThemePalette& pal) {
    if (temp_c >= warn_c) return pal.hot;
    if (temp_c >= warn_c - 8.0) return pal.warn;
    return pal.val_primary;
}

Rgba ram_color_rgba(double used_gb, double warn_gb, double crit_gb, const ThemePalette& pal) {
    if (used_gb < warn_gb) return pal.fps_high;
    if (used_gb < crit_gb) return pal.warn;
    return pal.hot;
}

std::wstring truncate_wide(const std::string& utf8, size_t max_chars) {
    std::wstring w = win::utf8_to_wide(utf8);
    if (w.size() <= max_chars) return w;
    if (max_chars <= 3) return w.substr(0, max_chars);
    return w.substr(0, max_chars - 1) + L"\u2026";
}

bool has_any_gpu_metric(const OsdMetricsConfig& m) {
    return m.show_gpu_util || m.show_gpu_temp || m.show_gpu_vram ||
           m.show_gpu_power || m.show_gpu_clock;
}

bool has_any_cpu_metric(const OsdMetricsConfig& m) {
    return m.show_cpu_util || m.show_cpu_temp || m.show_cpu_clock;
}

bool has_any_sys_metric(const OsdMetricsConfig& m) {
    return m.show_battery || m.show_time;
}

size_t hash_graph(const std::vector<float>& ft, const std::vector<float>& fps) {
    size_t h = ft.size() * 1315423911u + fps.size() * 2654435761u;
    size_t step_ft = (std::max<size_t>)(1, ft.size() / 16);
    for (size_t i = 0; i < ft.size(); i += step_ft) {
        h ^= std::hash<int>{}(static_cast<int>(std::llround(ft[i] * 10.0f))) + 0x9e3779b9u + (h << 6) + (h >> 2);
    }
    if (!ft.empty()) {
        h ^= std::hash<int>{}(static_cast<int>(std::llround(ft.back() * 10.0f))) + 0x9e3779b9u + (h << 6) + (h >> 2);
    }
    size_t step_fps = (std::max<size_t>)(1, fps.size() / 16);
    for (size_t i = 0; i < fps.size(); i += step_fps) {
        h ^= std::hash<int>{}(static_cast<int>(std::llround(fps[i]))) + 0x9e3779b9u + (h << 6) + (h >> 2);
    }
    if (!fps.empty()) {
        h ^= std::hash<int>{}(static_cast<int>(std::llround(fps.back()))) + 0x9e3779b9u + (h << 6) + (h >> 2);
    }
    return h;
}

std::wstring build_gpu_line(const TelemetrySnapshot& t, const OsdMetricsConfig& m) {
    std::wstring out;
    wchar_t buf[64]{};
    auto append = [&](const wchar_t* s) {
        if (!out.empty()) out += L"  ";
        out += s;
    };
    if (!t.nvml_available && t.igpu_util_pct <= 0.0) {
        return L"N/A";
    }
    if (m.show_gpu_util) {
        double util = t.nvml_available ? t.rtx_gpu_util_pct : t.igpu_util_pct;
        swprintf_s(buf, L"%.0f%%", util);
        append(buf);
    }
    if (m.show_gpu_temp && t.nvml_available) {
        swprintf_s(buf, L"%.0f\u00B0C", t.rtx_temp_c);
        append(buf);
    }
    if (m.show_gpu_vram && t.nvml_available) {
        swprintf_s(buf, L"%.1f/%.1fG", t.rtx_vram_used_mb / 1024.0, t.rtx_vram_total_mb / 1024.0);
        append(buf);
    }
    if (m.show_gpu_power && t.nvml_available) {
        swprintf_s(buf, L"%.0fW", t.rtx_power_w);
        append(buf);
    }
    if (m.show_gpu_clock && t.nvml_available) {
        swprintf_s(buf, L"%uMHz", t.rtx_gpu_clock_mhz);
        append(buf);
    }
    if (out.empty()) return L"N/A";
    return out;
}

std::wstring build_cpu_line(const TelemetrySnapshot& t, const OsdMetricsConfig& m) {
    std::wstring out;
    wchar_t buf[64]{};
    auto append = [&](const wchar_t* s) {
        if (!out.empty()) out += L"  ";
        out += s;
    };
    if (m.show_cpu_util) {
        swprintf_s(buf, L"%.0f%%", t.cpu_pct);
        append(buf);
    }
    if (m.show_cpu_temp) {
        if (t.cpu_temp_available) swprintf_s(buf, L"%.0f\u00B0C", t.cpu_temp_c);
        else wcscpy_s(buf, L"N/A");
        append(buf);
    }
    if (m.show_cpu_clock) {
        swprintf_s(buf, L"%.2fGHz", t.cpu_mhz / 1000.0);
        append(buf);
    }
    return out;
}

std::wstring build_ram_line(const TelemetrySnapshot& t) {
    double pct = t.ram_used_pct;
    if (pct <= 0.0 && t.ram_total_gb > 0.1) pct = (t.ram_used_gb / t.ram_total_gb) * 100.0;
    wchar_t buf[64]{};
    swprintf_s(buf, L"%.1f/%.1fG (%.0f%%)", t.ram_used_gb, t.ram_total_gb, pct);
    return buf;
}

std::wstring build_sys_line(const TelemetrySnapshot& t, const OsdMetricsConfig& m) {
    std::wstring out;
    auto append = [&](const std::wstring& s) {
        if (!out.empty()) out += L"  ";
        out += s;
    };
    if (m.show_battery) {
        if (t.has_battery) {
            wchar_t buf[32]{};
            swprintf_s(buf, L"%s %d%%", t.on_battery ? L"BAT" : L"AC", std::clamp(t.battery_pct, 0, 100));
            append(buf);
        } else {
            append(L"AC");
        }
    }
    if (m.show_time) {
        append(format_local_time_hhmm());
    }
    return out;
}

FpsTelemetry make_preview_sample(const FpsTelemetry& real_fps) {
    FpsTelemetry f;
    f.active = true;
    f.etw_running = real_fps.etw_running;
    f.needs_etw_permission = real_fps.needs_etw_permission;
    f.game_detected = false;
    f.target_name = "Preview Sample";
    f.api_tag = "PREVIEW";
    f.fps = 144.0;
    f.frametime_ms = 6.9;
    f.raw_frametime_ms = 6.9;
    f.avg_fps = 138.0;
    f.low_1pct_fps = 112.0;
    f.low_01pct_fps = 94.0;

    constexpr int kN = 64;
    f.graph_frametimes_ms.reserve(kN);
    f.graph_fps.reserve(kN);
    for (int i = 0; i < kN; ++i) {
        float wave = 6.9f + 0.7f * std::sin(i * 0.35f) + 0.35f * std::cos(i * 0.9f);
        if (i == 42) wave = 19.2f;
        else if (i == 43) wave = 10.8f;
        else if (i == 18) wave = 9.1f;
        f.graph_frametimes_ms.push_back(wave);
        f.graph_fps.push_back(1000.0f / (std::max)(wave, 0.5f));
    }
    return f;
}

struct StripSegment {
    std::wstring text;
    Rgba color;
};

std::vector<StripSegment> build_strip_segments(const FpsOverlayData& d, const FpsTelemetry& fps, const ThemePalette& pal) {
    const auto& m = d.osd.metrics;
    const auto& t = d.telemetry;
    std::vector<StripSegment> segs;
    wchar_t buf[96]{};

    bool has_fps_val = fps.active || d.preview_mode;
    if (m.show_fps) {
        if (has_fps_val) swprintf_s(buf, L"%.0f FPS", fps.fps);
        else wcscpy_s(buf, L"-- FPS");
        segs.push_back({buf, has_fps_val ? fps_color(fps.fps, pal) : pal.val_muted});
    }
    if (m.show_frametime) {
        if (has_fps_val) swprintf_s(buf, L"%.1f ms", fps.frametime_ms);
        else wcscpy_s(buf, L"-- ms");
        segs.push_back({buf, has_fps_val ? frametime_color(fps.frametime_ms, pal) : pal.val_muted});
    }
    if (m.show_avg_fps) {
        if (has_fps_val) swprintf_s(buf, L"AVG %.0f", fps.avg_fps);
        else wcscpy_s(buf, L"AVG --");
        segs.push_back({buf, pal.val_primary});
    }
    if (m.show_low_1pct) {
        if (has_fps_val && fps.low_1pct_fps > 0.1) swprintf_s(buf, L"1%% %.0f", fps.low_1pct_fps);
        else wcscpy_s(buf, L"1%% --");
        segs.push_back({buf, pal.val_primary});
    }
    if (m.show_low_01pct) {
        if (has_fps_val && fps.low_01pct_fps > 0.1) swprintf_s(buf, L"0.1%% %.0f", fps.low_01pct_fps);
        else wcscpy_s(buf, L"0.1%% --");
        segs.push_back({buf, pal.val_muted});
    }
    if (m.show_api_and_app && !fps.api_tag.empty()) {
        segs.push_back({win::utf8_to_wide(fps.api_tag), pal.accent});
    }
    if (has_any_gpu_metric(m)) {
        std::wstring gs = L"GPU " + build_gpu_line(t, m);
        Rgba gc = (t.nvml_available && m.show_gpu_temp)
                      ? temp_color(t.rtx_temp_c, d.thermal_warn_c, pal)
                      : pal.label_gpu;
        segs.push_back({std::move(gs), gc});
    }
    if (has_any_cpu_metric(m)) {
        std::wstring cs = L"CPU " + build_cpu_line(t, m);
        Rgba cc = (t.cpu_temp_available && m.show_cpu_temp)
                      ? temp_color(t.cpu_temp_c, 85.0, pal)
                      : pal.val_primary;
        segs.push_back({std::move(cs), cc});
    }
    if (m.show_ram) {
        segs.push_back({L"RAM " + build_ram_line(t), ram_color_rgba(t.ram_used_gb, d.ram_warn_gb, d.ram_critical_gb, pal)});
    }
    if (has_any_sys_metric(m)) {
        segs.push_back({build_sys_line(t, m), pal.val_primary});
    }
    if (segs.empty()) {
        segs.push_back({L"OSD", pal.val_muted});
    }
    return segs;
}

struct MsiTableRow {
    std::wstring label;
    Rgba label_color;
    std::vector<StripSegment> values;
};

std::vector<MsiTableRow> build_msi_rows(const FpsOverlayData& d, const FpsTelemetry& fps, const ThemePalette& pal) {
    const auto& m = d.osd.metrics;
    const auto& t = d.telemetry;
    std::vector<MsiTableRow> rows;
    bool has_fps_val = fps.active || d.preview_mode;
    wchar_t buf[64]{};

    if (has_any_gpu_metric(m)) {
        Rgba vc = (t.nvml_available && m.show_gpu_temp)
                      ? temp_color(t.rtx_temp_c, d.thermal_warn_c, pal)
                      : pal.val_primary;
        rows.push_back({L"GPU", pal.label_gpu, {{build_gpu_line(t, m), vc}}});
    }
    if (has_any_cpu_metric(m)) {
        Rgba vc = (t.cpu_temp_available && m.show_cpu_temp)
                      ? temp_color(t.cpu_temp_c, 85.0, pal)
                      : pal.val_primary;
        rows.push_back({L"CPU", pal.label_cpu, {{build_cpu_line(t, m), vc}}});
    }
    if (m.show_ram) {
        Rgba vc = ram_color_rgba(t.ram_used_gb, d.ram_warn_gb, d.ram_critical_gb, pal);
        rows.push_back({L"RAM", pal.label_ram, {{build_ram_line(t), vc}}});
    }
    if (has_any_sys_metric(m)) {
        rows.push_back({L"SYS", pal.label_sys, {{build_sys_line(t, m), pal.val_primary}}});
    }

    if (m.show_fps || m.show_frametime || (m.show_api_and_app && !fps.api_tag.empty())) {
        std::wstring api_lbl = (m.show_api_and_app && !fps.api_tag.empty())
                                   ? win::utf8_to_wide(fps.api_tag)
                                   : std::wstring(L"FPS");
        std::vector<StripSegment> vals;
        if (m.show_fps) {
            if (has_fps_val) swprintf_s(buf, L"%.0f FPS", fps.fps);
            else wcscpy_s(buf, L"-- FPS");
            vals.push_back({buf, has_fps_val ? fps_color(fps.fps, pal) : pal.val_muted});
        }
        if (m.show_frametime) {
            if (has_fps_val) swprintf_s(buf, L"%.1f ms", fps.frametime_ms);
            else wcscpy_s(buf, L"-- ms");
            vals.push_back({buf, has_fps_val ? frametime_color(fps.frametime_ms, pal) : pal.val_muted});
        }
        if (vals.empty() && m.show_api_and_app && !fps.target_name.empty()) {
            vals.push_back({truncate_wide(fps.target_name, 16), pal.val_primary});
        }
        if (!vals.empty()) {
            rows.push_back({std::move(api_lbl), pal.label_fps, std::move(vals)});
        }
    }

    if (m.show_avg_fps || m.show_low_1pct || m.show_low_01pct) {
        std::vector<StripSegment> vals;
        if (m.show_avg_fps) {
            if (has_fps_val) swprintf_s(buf, L"%.0f", fps.avg_fps);
            else wcscpy_s(buf, L"--");
            vals.push_back({buf, pal.val_primary});
        }
        if (m.show_low_1pct) {
            if (has_fps_val && fps.low_1pct_fps > 0.1) swprintf_s(buf, L"1%% %.0f", fps.low_1pct_fps);
            else wcscpy_s(buf, L"1%% --");
            vals.push_back({buf, pal.val_primary});
        }
        if (m.show_low_01pct) {
            if (has_fps_val && fps.low_01pct_fps > 0.1) swprintf_s(buf, L"0.1%% %.0f", fps.low_01pct_fps);
            else wcscpy_s(buf, L"0.1%% --");
            vals.push_back({buf, pal.val_muted});
        }
        rows.push_back({L"AVG", pal.label_fps, std::move(vals)});
    }
    return rows;
}

} // namespace

FpsOverlay::~FpsOverlay() {
    set_timer_active(false);
    release_fonts();
    release_dib();
    if (hwnd_) {
        HWND hw = static_cast<HWND>(hwnd_);
        SetWindowLongPtrW(hw, GWLP_USERDATA, 0);
        DestroyWindow(hw);
        hwnd_ = nullptr;
    }
}

bool FpsOverlay::init(void* hinstance, FpsOverlayCallbacks callbacks) {
    hinstance_ = hinstance ? hinstance : GetModuleHandleW(nullptr);
    cb_ = std::move(callbacks);
    HINSTANCE hi = static_cast<HINSTANCE>(hinstance_);

    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = reinterpret_cast<WNDPROC>(&FpsOverlay::wnd_proc);
        wc.hInstance = hi;
        wc.lpszClassName = kFpsHudClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
        registered = true;
    }

    HWND hw = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT,
        kFpsHudClass,
        L"Control Local FPS OSD",
        WS_POPUP,
        kScreenMarginPx, kScreenMarginPx, 240, 96,
        nullptr, nullptr, hi, this);
    if (!hw) return false;
    hwnd_ = hw;
    return true;
}

void FpsOverlay::release_fonts() {
    auto del = [](void*& f) {
        if (f) {
            DeleteObject(static_cast<HFONT>(f));
            f = nullptr;
        }
    };
    del(font_fps_);
    del(font_med_);
    del(font_sm_);
    del(font_xs_);
    font_dpi_ = 0;
}

void FpsOverlay::ensure_fonts(unsigned int dpi) {
    if (font_fps_ && font_med_ && font_sm_ && font_xs_ && font_dpi_ == dpi) return;
    release_fonts();
    auto mk = [dpi](int h_px, int weight) -> HFONT {
        return CreateFontW(-MulDiv(h_px, static_cast<int>(dpi), 96), 0, 0, 0, weight,
                           FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    };
    font_fps_ = mk(20, FW_BOLD);
    font_med_ = mk(11, FW_SEMIBOLD);
    font_sm_ = mk(10, FW_SEMIBOLD);
    font_xs_ = mk(9, FW_SEMIBOLD);
    font_dpi_ = dpi;
}

void FpsOverlay::release_dib() {
    if (mem_dc_) {
        DeleteDC(static_cast<HDC>(mem_dc_));
        mem_dc_ = nullptr;
    }
    if (dib_) {
        DeleteObject(static_cast<HBITMAP>(dib_));
        dib_ = nullptr;
        dib_bits_ = nullptr;
    }
    if (scratch_dc_) {
        DeleteDC(static_cast<HDC>(scratch_dc_));
        scratch_dc_ = nullptr;
    }
    if (scratch_dib_) {
        DeleteObject(static_cast<HBITMAP>(scratch_dib_));
        scratch_dib_ = nullptr;
        scratch_bits_ = nullptr;
    }
    dib_w_ = 0;
    dib_h_ = 0;
}

bool FpsOverlay::ensure_dib(int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (dib_ && scratch_dib_ && dib_w_ == w && dib_h_ == h) return true;
    release_dib();

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    HDC screen = GetDC(nullptr);
    HDC mdc = CreateCompatibleDC(screen);
    HDC sdc = CreateCompatibleDC(screen);
    void* mbits = nullptr;
    void* sbits = nullptr;
    HBITMAP mbmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &mbits, nullptr, 0);
    HBITMAP sbmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &sbits, nullptr, 0);
    ReleaseDC(nullptr, screen);

    if (!mdc || !sdc || !mbmp || !sbmp || !mbits || !sbits) {
        if (mbmp) DeleteObject(mbmp);
        if (sbmp) DeleteObject(sbmp);
        if (mdc) DeleteDC(mdc);
        if (sdc) DeleteDC(sdc);
        return false;
    }
    SelectObject(mdc, mbmp);
    SelectObject(sdc, sbmp);
    SetBkMode(sdc, TRANSPARENT);
    SetTextColor(sdc, RGB(255, 255, 255));

    mem_dc_ = mdc;
    dib_ = mbmp;
    dib_bits_ = static_cast<uint32_t*>(mbits);
    scratch_dc_ = sdc;
    scratch_dib_ = sbmp;
    scratch_bits_ = static_cast<uint32_t*>(sbits);
    dib_w_ = w;
    dib_h_ = h;
    return true;
}

void FpsOverlay::apply_click_through_style(bool click_through) {
    HWND hw = static_cast<HWND>(hwnd_);
    if (!hw) return;
    LONG_PTR ex = GetWindowLongPtrW(hw, GWL_EXSTYLE);
    LONG_PTR next = click_through ? (ex | WS_EX_TRANSPARENT) : (ex & ~WS_EX_TRANSPARENT);
    if (next != ex) {
        SetWindowLongPtrW(hw, GWL_EXSTYLE, next);
        SetWindowPos(hw, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
}

void FpsOverlay::set_timer_active(bool active, unsigned int interval_ms) {
    HWND hw = static_cast<HWND>(hwnd_);
    if (!hw) return;
    if (!active) {
        if (timer_active_) {
            KillTimer(hw, kTimerRefresh);
            timer_active_ = false;
            timer_interval_ms_ = 0;
        }
        return;
    }
    if (!timer_active_ || timer_interval_ms_ != interval_ms) {
        SetTimer(hw, kTimerRefresh, interval_ms, nullptr);
        timer_active_ = true;
        timer_interval_ms_ = interval_ms;
    }
}

void FpsOverlay::set_drag_unlocked(bool unlocked) {
    if (drag_unlocked_ == unlocked) return;
    drag_unlocked_ = unlocked;
    data_.drag_unlocked = unlocked;
    dragging_ = false;
    apply_click_through_style(!unlocked);
    has_paint_key_ = false;
    if (visible_) render_and_present(false);
}

void FpsOverlay::hide() {
    if (!visible_ && !timer_active_) return;
    visible_ = false;
    data_.visible = false;
    dragging_ = false;
    set_timer_active(false);
    if (hwnd_) ShowWindow(static_cast<HWND>(hwnd_), SW_HIDE);
}

void FpsOverlay::force_repaint() {
    has_paint_key_ = false;
    if (visible_) render_and_present(true);
}

void FpsOverlay::update(const FpsOverlayData& data) {
    if (!hwnd_) return;
    bool pos_changed = (data_.osd.corner != data.osd.corner) ||
                       (data_.osd.custom_x != data.osd.custom_x) ||
                       (data_.osd.custom_y != data.osd.custom_y) ||
                       (data_.osd.layout != data.osd.layout) ||
                       (data_.osd.scale_pct != data.osd.scale_pct) ||
                       (data_.osd.graph_height_px != data.osd.graph_height_px);
    data_ = data;
    if (drag_unlocked_ != data.drag_unlocked) {
        drag_unlocked_ = data.drag_unlocked;
        apply_click_through_style(!drag_unlocked_);
    }

    if (!data.visible) {
        hide();
        return;
    }

    bool was_hidden = !visible_;
    visible_ = true;
    set_timer_active(true, refresh_interval_ms_for(data_.osd.refresh_hz));
    if (was_hidden) {
        has_paint_key_ = false;
        render_and_present(true);
        ShowWindow(static_cast<HWND>(hwnd_), SW_SHOWNOACTIVATE);
        SetWindowPos(static_cast<HWND>(hwnd_), HWND_TOPMOST, cur_x_, cur_y_, dib_w_, dib_h_, SWP_NOACTIVATE);
    } else {
        render_and_present(pos_changed);
    }
}

FpsTelemetry FpsOverlay::resolve_display_fps(const FpsOverlayData& d) const {
    FpsTelemetry live = cb_.on_sample_fps ? cb_.on_sample_fps(win::now_epoch_ms()) : d.telemetry.fps;
    if (d.preview_mode && !live.active) {
        return make_preview_sample(live);
    }
    return live;
}

FpsOverlay::PaintKey FpsOverlay::compute_paint_key(const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi) const {
    PaintKey k;
    k.preview_mode = d.preview_mode;
    k.drag_unlocked = drag_unlocked_;
    k.fps_active = fps.active;
    k.etw_running = fps.etw_running;
    k.needs_etw_perm = fps.needs_etw_permission;
    k.target_name = fps.target_name;
    k.api_tag = fps.api_tag;
    k.fps_int = static_cast<int>(std::llround(fps.fps));
    k.ft_tenths = static_cast<int>(std::llround(fps.frametime_ms * 10.0));
    k.avg_int = static_cast<int>(std::llround(fps.avg_fps));
    k.low1_int = static_cast<int>(std::llround(fps.low_1pct_fps));
    k.low01_int = static_cast<int>(std::llround(fps.low_01pct_fps));
    k.graph_hash = d.osd.metrics.show_graph ? hash_graph(fps.graph_frametimes_ms, fps.graph_fps) : 0;

    const auto& t = d.telemetry;
    const auto& m = d.osd.metrics;
    if (has_any_gpu_metric(m)) {
        k.nvml_available = t.nvml_available;
        k.gpu_util = static_cast<int>(std::llround(t.nvml_available ? t.rtx_gpu_util_pct : t.igpu_util_pct));
        k.gpu_temp = static_cast<int>(std::llround(t.rtx_temp_c));
        k.gpu_vram_used_t = static_cast<int>(std::llround(t.rtx_vram_used_mb / 102.4));
        k.gpu_vram_total_t = static_cast<int>(std::llround(t.rtx_vram_total_mb / 102.4));
        k.gpu_pwr = static_cast<int>(std::llround(t.rtx_power_w));
        k.gpu_clk = t.rtx_gpu_clock_mhz;
        k.gpu_hot = (t.rtx_temp_c >= d.thermal_warn_c);
    }
    if (has_any_cpu_metric(m)) {
        k.cpu_util = static_cast<int>(std::llround(t.cpu_pct));
        k.cpu_temp_avail = t.cpu_temp_available;
        k.cpu_temp = static_cast<int>(std::llround(t.cpu_temp_c));
        k.cpu_ghz_h = static_cast<int>(std::llround(t.cpu_mhz / 10.0));
    }
    if (m.show_ram) {
        k.ram_used_t = static_cast<int>(std::llround(t.ram_used_gb * 10.0));
        k.ram_total_t = static_cast<int>(std::llround(t.ram_total_gb * 10.0));
        k.ram_pct = static_cast<int>(std::llround(t.ram_used_pct));
        if (t.ram_used_gb < d.ram_warn_gb) k.ram_color_bucket = 0;
        else if (t.ram_used_gb < d.ram_critical_gb) k.ram_color_bucket = 1;
        else k.ram_color_bucket = 2;
    }
    if (m.show_battery) {
        k.has_battery = t.has_battery;
        k.on_battery = t.on_battery;
        k.battery_pct = t.battery_pct;
    }
    if (m.show_time) {
        k.time_minute = current_time_minute();
    }
    k.osd = d.osd;
    k.dpi = dpi;
    return k;
}

int FpsOverlay::measure_text_w(const wchar_t* text, void* font_p) const {
    if (!text || !text[0] || !scratch_dc_) return 0;
    HDC dc = static_cast<HDC>(scratch_dc_);
    HGDIOBJ old = SelectObject(dc, static_cast<HFONT>(font_p));
    SIZE sz{};
    GetTextExtentPoint32W(dc, text, static_cast<int>(std::wcslen(text)), &sz);
    SelectObject(dc, old);
    return sz.cx;
}

void FpsOverlay::draw_text_aa(int x, int y, int max_w, int max_h, const wchar_t* text, void* font_p,
                              uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool strong_shadow, unsigned int flags) {
    if (!text || !text[0] || !dib_bits_ || !scratch_bits_ || !scratch_dc_) return;
    if (max_w <= 0 || max_h <= 0 || x >= dib_w_ || y >= dib_h_) return;

    int cw = (std::min)(max_w, dib_w_ - (std::max)(0, x));
    int ch = (std::min)(max_h, dib_h_ - (std::max)(0, y));
    if (cw <= 0 || ch <= 0) return;

    for (int row = 0; row < ch; ++row) {
        std::fill_n(scratch_bits_ + row * dib_w_, cw, 0u);
    }

    HDC sdc = static_cast<HDC>(scratch_dc_);
    HGDIOBJ old = SelectObject(sdc, static_cast<HFONT>(font_p));
    RECT rc{0, 0, cw, ch};
    DrawTextW(sdc, text, -1, &rc, DT_SINGLELINE | DT_NOPREFIX | flags);
    SelectObject(sdc, old);

    // Composite drop-shadow first so glyphs remain razor sharp over bright game scenes at 0% opacity.
    auto composite = [&](int ox, int oy, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t ca) {
        for (int row = 0; row < ch; ++row) {
            int dy = y + row + oy;
            if (dy < 0 || dy >= dib_h_) continue;
            const uint32_t* srow = scratch_bits_ + row * dib_w_;
            uint32_t* drow = dib_bits_ + dy * dib_w_;
            for (int col = 0; col < cw; ++col) {
                int dx = x + col + ox;
                if (dx < 0 || dx >= dib_w_) continue;
                uint32_t px = srow[col];
                if (px == 0) continue;
                uint32_t cov = (std::max)({(px >> 16) & 0xFFu, (px >> 8) & 0xFFu, px & 0xFFu});
                if (cov == 0) continue;
                uint8_t sa = static_cast<uint8_t>((static_cast<uint32_t>(ca) * cov + 127u) / 255u);
                blend_pixel(drow[dx], cr, cg, cb, sa);
            }
        }
    };

    if (strong_shadow) {
        composite(-1, 0, 0, 0, 0, 175);
        composite(1, 0, 0, 0, 0, 175);
        composite(0, -1, 0, 0, 0, 175);
        composite(0, 1, 0, 0, 0, 195);
        composite(1, 1, 0, 0, 0, 210);
    } else {
        composite(1, 1, 0, 0, 0, 155);
    }
    composite(0, 0, r, g, b, a);
}

void FpsOverlay::draw_pill_bg(int x, int y, int pw, int ph, uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                              uint8_t br, uint8_t bg, uint8_t bb, uint8_t ba) {
    float cx = x + pw * 0.5f;
    float cy = y + ph * 0.5f;
    float hx = pw * 0.5f - 0.5f;
    float hy = ph * 0.5f - 0.5f;
    float rad = (std::min)(4.0f, hy);

    int x0 = (std::max)(0, x);
    int y0 = (std::max)(0, y);
    int x1 = (std::min)(dib_w_, x + pw);
    int y1 = (std::min)(dib_h_, y + ph);
    for (int py = y0; py < y1; ++py) {
        for (int px = x0; px < x1; ++px) {
            float d = rounded_rect_sdf(px + 0.5f, py + 0.5f, cx, cy, hx, hy, rad);
            float fill_cov = std::clamp(0.5f - d, 0.0f, 1.0f);
            float bd_cov = std::clamp(1.0f - std::fabs(d + 0.5f), 0.0f, 1.0f);
            if (fill_cov > 0.0f && a > 0) {
                blend_pixel(dib_bits_[py * dib_w_ + px], r, g, b,
                            static_cast<uint8_t>(std::lround(a * fill_cov)));
            }
            if (bd_cov > 0.0f && ba > 0) {
                blend_pixel(dib_bits_[py * dib_w_ + px], br, bg, bb,
                            static_cast<uint8_t>(std::lround(ba * bd_cov)));
            }
        }
    }
}

void FpsOverlay::draw_rounded_bg(int w, int h, float radius, uint8_t bg_alpha, bool unlocked_border,
                                 bool show_border, const std::string& theme) {
    if (bg_alpha == 0 && !unlocked_border) return;
    const ThemePalette& pal = theme_palette(theme);
    float cx = w * 0.5f;
    float cy = h * 0.5f;
    float hx = w * 0.5f - 0.5f;
    float hy = h * 0.5f - 0.5f;
    float r = (std::min)(radius, (std::min)(hx, hy));

    Rgba bd = unlocked_border ? Rgba{34, 211, 238, 240}
                              : (show_border && bg_alpha > 0 ? pal.border : Rgba{0, 0, 0, 0});
    uint8_t eff_bg_a = (unlocked_border && bg_alpha < 64) ? 64 : bg_alpha;

    for (int py = 0; py < h; ++py) {
        float t = (h > 1) ? (static_cast<float>(py) / (h - 1)) : 0.0f;
        uint8_t gr = static_cast<uint8_t>(std::lround(pal.bg_top.r * (1.0f - t) + pal.bg_bot.r * t));
        uint8_t gg = static_cast<uint8_t>(std::lround(pal.bg_top.g * (1.0f - t) + pal.bg_bot.g * t));
        uint8_t gb = static_cast<uint8_t>(std::lround(pal.bg_top.b * (1.0f - t) + pal.bg_bot.b * t));

        uint32_t* row = dib_bits_ + py * w;
        for (int px = 0; px < w; ++px) {
            float d = rounded_rect_sdf(px + 0.5f, py + 0.5f, cx, cy, hx, hy, r);
            if (eff_bg_a > 0) {
                float bg_cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                if (bg_cov > 0.0f) {
                    blend_pixel(row[px], gr, gg, gb, static_cast<uint8_t>(std::lround(eff_bg_a * bg_cov)));
                }
            }
            if (bd.a > 0) {
                float bd_w = unlocked_border ? 1.5f : 1.0f;
                float bd_cov = std::clamp(bd_w - std::fabs(d + 0.5f), 0.0f, 1.0f);
                if (bd_cov > 0.0f) {
                    blend_pixel(row[px], bd.r, bd.g, bd.b, static_cast<uint8_t>(std::lround(bd.a * bd_cov)));
                }
            }
        }
    }
}

void FpsOverlay::draw_graph(int gx, int gy, int gw, int gh, const FpsTelemetry& fps,
                            const std::string& graph_mode, const std::string& theme,
                            bool show_ref_labels, bool strong_shadow, unsigned int dpi) {
    if (gw < 16 || gh < 12) return;
    const ThemePalette& pal = theme_palette(theme);
    bool is_fps = (graph_mode == "fps");
    const auto& src = is_fps ? fps.graph_fps : fps.graph_frametimes_ms;

    if (!strong_shadow) {
        draw_pill_bg(gx, gy, gw, gh, 8, 12, 18, 72, pal.border.r, pal.border.g, pal.border.b, 24);
    }

    float max_val = is_fps ? 120.0f : 33.3f;
    for (float v : src) {
        if (v > max_val) max_val = v;
    }
    max_val = is_fps ? (std::min)(500.0f, std::ceil(max_val / 30.0f) * 30.0f)
                     : (std::min)(100.0f, (std::max)(25.0f, max_val * 1.12f));

    auto val_to_y = [&](float v) -> float {
        float t = std::clamp(v / max_val, 0.0f, 1.0f);
        return (gy + gh - 2) - t * (gh - 4);
    };

    auto draw_dashed_h = [&](float y_f, Rgba col) {
        int iy = static_cast<int>(std::lround(y_f));
        if (iy < gy + 1 || iy >= gy + gh - 1) return;
        for (int x = gx + 2; x < gx + gw - 2; ++x) {
            if (((x - gx) / 4) % 2 == 0) {
                blend_pixel(dib_bits_[iy * dib_w_ + x], col.r, col.g, col.b, col.a);
            }
        }
    };

    if (is_fps) {
        if (max_val >= 60.0f) draw_dashed_h(val_to_y(60.0f), {pal.fps_high.r, pal.fps_high.g, pal.fps_high.b, 70});
        if (max_val >= 120.0f) draw_dashed_h(val_to_y(120.0f), {pal.val_muted.r, pal.val_muted.g, pal.val_muted.b, 58});
        if (show_ref_labels) {
            draw_text_aa(gx + gw - s_px(24, dpi), static_cast<int>(val_to_y(60.0f)) - s_px(10, dpi),
                         s_px(24, dpi), s_px(12, dpi), L"60", font_xs_,
                         pal.val_muted.r, pal.val_muted.g, pal.val_muted.b, 180, strong_shadow, DT_RIGHT);
        }
    } else {
        draw_dashed_h(val_to_y(8.3f), {pal.ft_fast.r, pal.ft_fast.g, pal.ft_fast.b, 62});
        draw_dashed_h(val_to_y(16.7f), {pal.ft_mid.r, pal.ft_mid.g, pal.ft_mid.b, 80});
        if (show_ref_labels) {
            draw_text_aa(gx + gw - s_px(38, dpi), static_cast<int>(val_to_y(16.7f)) - s_px(11, dpi),
                         s_px(36, dpi), s_px(12, dpi), L"16.7ms", font_xs_,
                         pal.ft_mid.r, pal.ft_mid.g, pal.ft_mid.b, 185, strong_shadow, DT_RIGHT);
        }
    }

    if (src.size() < 2) {
        if (show_ref_labels) {
            draw_text_aa(gx, gy + (gh - s_px(12, dpi)) / 2, gw, s_px(14, dpi),
                         fps.needs_etw_permission ? L"ETW permission needed" : L"Waiting for frames\u2026",
                         font_xs_, pal.val_muted.r, pal.val_muted.g, pal.val_muted.b, 190, strong_shadow, DT_CENTER | DT_VCENTER);
        }
        return;
    }

    int count = static_cast<int>(src.size());
    int inner_w = gw - 4;
    auto x_for_idx = [&](int i) -> float {
        return gx + 2 + (static_cast<float>(i) * inner_w) / (count - 1);
    };

    for (int col = 0; col <= inner_w; ++col) {
        int px = gx + 2 + col;
        float fidx = (static_cast<float>(col) * (count - 1)) / (std::max)(1, inner_w);
        int i0 = std::clamp(static_cast<int>(fidx), 0, count - 1);
        int i1 = (std::min)(count - 1, i0 + 1);
        float frac = fidx - i0;
        float val = src[i0] * (1.0f - frac) + src[i1] * frac;
        int cy = static_cast<int>(std::lround(val_to_y(val)));
        Rgba sc = is_fps ? fps_color(val, pal) : frametime_color(val, pal);
        int span = (std::max)(1, (gy + gh - 2) - cy);
        for (int py = cy; py < gy + gh - 1; ++py) {
            if (py < gy + 1 || py >= dib_h_) continue;
            float ft = 1.0f - static_cast<float>(py - cy) / span;
            uint8_t fa = static_cast<uint8_t>(std::lround((strong_shadow ? 38.0f : 58.0f) * ft * ft + 4.0f));
            blend_pixel(dib_bits_[py * dib_w_ + px], sc.r, sc.g, sc.b, fa);
        }
    }

    for (int i = 1; i < count; ++i) {
        float x0 = x_for_idx(i - 1);
        float y0 = val_to_y(src[i - 1]);
        float x1 = x_for_idx(i);
        float y1 = val_to_y(src[i]);
        float peak = is_fps ? (std::min)(src[i - 1], src[i]) : (std::max)(src[i - 1], src[i]);
        Rgba sc = is_fps ? fps_color(peak, pal) : frametime_color(peak, pal);
        if (strong_shadow) {
            draw_wu_line(dib_bits_, dib_w_, dib_h_, x0, y0 + 1.0f, x1, y1 + 1.0f, {0, 0, 0, 175});
        }
        draw_wu_line(dib_bits_, dib_w_, dib_h_, x0, y0, x1, y1, sc);
    }
}

void FpsOverlay::measure_card(const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi, int& out_w, int& out_h) {
    const auto& m = d.osd.metrics;
    const auto& t = d.telemetry;
    int pad_x = s_px(10, dpi);
    int pad_y = s_px(7, dpi);
    int graph_h = normalize_graph_height_px(d.osd.graph_height_px);

    if (!scratch_dc_) ensure_dib(64, 64);

    int max_w = s_px(150, dpi);
    int total_h = pad_y * 2;

    bool has_fps_row = m.show_fps || m.show_frametime || (m.show_api_and_app && !(m.show_avg_fps || m.show_low_1pct || m.show_low_01pct));
    bool has_sec_row = m.show_avg_fps || m.show_low_1pct || m.show_low_01pct || (m.show_api_and_app && !fps.target_name.empty());
    bool has_gpu_row = has_any_gpu_metric(m);
    bool has_cpu_row = has_any_cpu_metric(m);
    bool has_ram_row = m.show_ram;
    bool has_sys_row = has_any_sys_metric(m);
    bool has_graph_row = m.show_graph;

    if (!has_fps_row && !has_sec_row && !has_gpu_row && !has_cpu_row && !has_ram_row && !has_sys_row && !has_graph_row) {
        out_w = s_px(156, dpi);
        out_h = s_px(32, dpi);
        return;
    }

    if (has_fps_row) {
        int rw = 0;
        if (m.show_fps) {
            wchar_t fbuf[24]{};
            if (fps.active || d.preview_mode) swprintf_s(fbuf, L"%.0f", (std::max)(fps.fps, 999.0));
            else wcscpy_s(fbuf, L"999");
            rw += measure_text_w(fbuf, font_fps_) + s_px(4, dpi) + measure_text_w(L"FPS", font_xs_) + s_px(12, dpi);
        }
        if (m.show_frametime) {
            wchar_t ftbuf[24]{};
            double sample_ft = (fps.active || d.preview_mode) ? (std::max)(fps.frametime_ms, 99.9) : 99.9;
            swprintf_s(ftbuf, L"%.1f ms", sample_ft);
            rw += measure_text_w(ftbuf, font_med_) + s_px(10, dpi);
        }
        if (m.show_api_and_app && !fps.api_tag.empty()) {
            rw += measure_text_w(win::utf8_to_wide(fps.api_tag).c_str(), font_xs_) + s_px(16, dpi);
        }
        max_w = (std::max)(max_w, rw);
        total_h += s_px(25, dpi);
    }
    if (has_sec_row) {
        int rw = 0;
        if (m.show_avg_fps) rw += measure_text_w(L"AVG 240", font_sm_) + s_px(10, dpi);
        if (m.show_low_1pct) rw += measure_text_w(L"1% 240", font_sm_) + s_px(10, dpi);
        if (m.show_low_01pct) rw += measure_text_w(L"0.1% 240", font_sm_) + s_px(10, dpi);
        if (m.show_api_and_app && !fps.target_name.empty()) {
            rw += measure_text_w(truncate_wide(fps.target_name, 14).c_str(), font_xs_) + s_px(6, dpi);
        }
        max_w = (std::max)(max_w, rw);
        total_h += s_px(16, dpi);
    }
    if (has_gpu_row) {
        std::wstring line = L"GPU  " + build_gpu_line(t, m);
        max_w = (std::max)(max_w, measure_text_w(line.c_str(), font_sm_) + s_px(8, dpi));
        total_h += s_px(16, dpi);
    }
    if (has_cpu_row) {
        std::wstring line = L"CPU  " + build_cpu_line(t, m);
        max_w = (std::max)(max_w, measure_text_w(line.c_str(), font_sm_) + s_px(8, dpi));
        total_h += s_px(16, dpi);
    }
    if (has_ram_row) {
        std::wstring line = L"RAM  " + build_ram_line(t);
        max_w = (std::max)(max_w, measure_text_w(line.c_str(), font_sm_) + s_px(8, dpi));
        total_h += s_px(16, dpi);
    }
    if (has_sys_row) {
        std::wstring line = L"SYS  " + build_sys_line(t, m);
        max_w = (std::max)(max_w, measure_text_w(line.c_str(), font_sm_) + s_px(8, dpi));
        total_h += s_px(16, dpi);
    }
    if (has_graph_row) {
        max_w = (std::max)(max_w, s_px(216, dpi));
        total_h += s_px(graph_h + 4, dpi);
    }
    if (drag_unlocked_) {
        max_w = (std::max)(max_w, s_px(184, dpi));
        total_h += s_px(15, dpi);
    }

    out_w = (std::min)(s_px(460, dpi), max_w + pad_x * 2);
    out_h = total_h;
}

void FpsOverlay::measure_msi(const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi, int& out_w, int& out_h) {
    if (!scratch_dc_) ensure_dib(64, 64);
    const ThemePalette& pal = theme_palette(d.osd.theme);
    auto rows = build_msi_rows(d, fps, pal);
    int pad_x = s_px(10, dpi);
    int pad_y = s_px(7, dpi);
    int col_lbl_w = s_px(42, dpi);
    int gap_w = s_px(10, dpi);
    int graph_h = normalize_graph_height_px(d.osd.graph_height_px);

    if (rows.empty() && !d.osd.metrics.show_graph) {
        out_w = s_px(156, dpi);
        out_h = s_px(32, dpi);
        return;
    }

    int max_val_w = s_px(120, dpi);
    for (const auto& row : rows) {
        col_lbl_w = (std::max)(col_lbl_w, measure_text_w(row.label.c_str(), font_xs_) + s_px(8, dpi));
        int vw = 0;
        for (size_t i = 0; i < row.values.size(); ++i) {
            if (i > 0) vw += gap_w;
            vw += measure_text_w(row.values[i].text.c_str(), font_sm_);
        }
        max_val_w = (std::max)(max_val_w, vw + s_px(4, dpi));
    }

    int content_w = col_lbl_w + max_val_w;
    if (d.osd.metrics.show_graph) content_w = (std::max)(content_w, s_px(216, dpi));
    if (drag_unlocked_) content_w = (std::max)(content_w, s_px(184, dpi));

    int total_h = pad_y * 2 + static_cast<int>(rows.size()) * s_px(16, dpi);
    if (d.osd.metrics.show_graph) total_h += s_px(graph_h + 6, dpi);
    if (drag_unlocked_) total_h += s_px(15, dpi);

    out_w = (std::min)(s_px(480, dpi), content_w + pad_x * 2);
    out_h = total_h;
}

void FpsOverlay::measure_strip(const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi, int& out_w, int& out_h) {
    if (!scratch_dc_) ensure_dib(64, 64);
    const ThemePalette& pal = theme_palette(d.osd.theme);
    auto segs = build_strip_segments(d, fps, pal);
    int w = s_px(10 + 10, dpi);
    int sep_w = measure_text_w(L"|", font_xs_) + s_px(10, dpi);
    for (size_t i = 0; i < segs.size(); ++i) {
        if (i > 0) w += sep_w;
        w += measure_text_w(segs[i].text.c_str(), font_sm_);
    }
    if (d.osd.metrics.show_graph) w += s_px(64, dpi);
    if (drag_unlocked_) w += s_px(48, dpi);
    out_w = (std::min)(s_px(1040, dpi), w + s_px(10, dpi));
    out_h = s_px(28, dpi);
}

void FpsOverlay::render_card(int w, int h, const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi) {
    const auto& m = d.osd.metrics;
    const auto& t = d.telemetry;
    const ThemePalette& pal = theme_palette(d.osd.theme);
    bool minimal = (d.osd.layout == "minimal") || (d.osd.opacity_pct <= 0);
    uint8_t bg_a = minimal ? 0 : static_cast<uint8_t>(std::lround(std::clamp(d.osd.opacity_pct, 0, 90) * 2.55f));
    bool strong_shadow = minimal || (d.osd.opacity_pct < 35);
    int graph_h = normalize_graph_height_px(d.osd.graph_height_px);

    draw_rounded_bg(w, h, static_cast<float>(s_px(10, dpi)), bg_a, drag_unlocked_, !minimal && d.osd.show_border, d.osd.theme);

    int pad_x = s_px(10, dpi);
    int y = s_px(7, dpi);
    int inner_w = w - pad_x * 2;
    bool has_fps_val = fps.active || d.preview_mode;

    bool has_fps_row = m.show_fps || m.show_frametime || (m.show_api_and_app && !(m.show_avg_fps || m.show_low_1pct || m.show_low_01pct));
    bool has_sec_row = m.show_avg_fps || m.show_low_1pct || m.show_low_01pct || (m.show_api_and_app && !fps.target_name.empty());
    bool has_gpu_row = has_any_gpu_metric(m);
    bool has_cpu_row = has_any_cpu_metric(m);
    bool has_ram_row = m.show_ram;
    bool has_sys_row = has_any_sys_metric(m);
    bool has_graph_row = m.show_graph;

    if (!has_fps_row && !has_sec_row && !has_gpu_row && !has_cpu_row && !has_ram_row && !has_sys_row && !has_graph_row) {
        draw_text_aa(pad_x, y, inner_w, s_px(18, dpi), L"OSD (no metrics selected)", font_sm_,
                     pal.val_muted.r, pal.val_muted.g, pal.val_muted.b, 220, strong_shadow, DT_CENTER | DT_VCENTER);
        return;
    }

    if (has_fps_row) {
        int x = pad_x;
        int row_h = s_px(24, dpi);
        if (m.show_fps) {
            wchar_t fbuf[24]{};
            if (has_fps_val) swprintf_s(fbuf, L"%.0f", fps.fps);
            else wcscpy_s(fbuf, L"--");
            Rgba fc = has_fps_val ? fps_color(fps.fps, pal) : pal.val_muted;
            int fw = measure_text_w(fbuf, font_fps_);
            draw_text_aa(x, y - s_px(2, dpi), fw + s_px(4, dpi), row_h + s_px(2, dpi), fbuf, font_fps_,
                         fc.r, fc.g, fc.b, 255, strong_shadow, DT_LEFT | DT_VCENTER);
            x += fw + s_px(4, dpi);
            int uw = measure_text_w(L"FPS", font_xs_);
            draw_text_aa(x, y + s_px(6, dpi), uw + s_px(4, dpi), s_px(14, dpi), L"FPS", font_xs_,
                         pal.label_fps.r, pal.label_fps.g, pal.label_fps.b, 235, strong_shadow, DT_LEFT | DT_VCENTER);
            x += uw + s_px(12, dpi);
        }

        if (m.show_api_and_app && !fps.api_tag.empty()) {
            std::wstring tag = win::utf8_to_wide(fps.api_tag);
            int tw = measure_text_w(tag.c_str(), font_xs_);
            int pw = tw + s_px(10, dpi);
            int ph = s_px(15, dpi);
            int px = w - pad_x - pw;
            int py = y + (row_h - ph) / 2;
            bool is_prev = (fps.api_tag == "PREVIEW");
            Rgba pcol = is_prev ? pal.warn : pal.accent;
            if (!minimal) {
                draw_pill_bg(px, py, pw, ph,
                             static_cast<uint8_t>(pcol.r / 4),
                             static_cast<uint8_t>(pcol.g / 4),
                             static_cast<uint8_t>(pcol.b / 4),
                             130, pcol.r, pcol.g, pcol.b, 125);
            }
            draw_text_aa(px, py, pw, ph, tag.c_str(), font_xs_,
                         pcol.r, pcol.g, pcol.b, 245, minimal, DT_CENTER | DT_VCENTER);
        }

        if (m.show_frametime) {
            wchar_t ftbuf[32]{};
            if (has_fps_val) swprintf_s(ftbuf, L"%.1f ms", fps.frametime_ms);
            else wcscpy_s(ftbuf, L"-- ms");
            Rgba ftc = has_fps_val ? frametime_color(fps.frametime_ms, pal) : pal.val_muted;
            int ftw = measure_text_w(ftbuf, font_med_);
            int rx = (m.show_api_and_app && !fps.api_tag.empty())
                         ? (w - pad_x - (measure_text_w(win::utf8_to_wide(fps.api_tag).c_str(), font_xs_) + s_px(18, dpi)) - ftw)
                         : (w - pad_x - ftw);
            int draw_x = (std::max)(x, rx);
            draw_text_aa(draw_x, y + s_px(3, dpi), ftw + s_px(4, dpi), s_px(18, dpi), ftbuf, font_med_,
                         ftc.r, ftc.g, ftc.b, 245, strong_shadow, DT_LEFT | DT_VCENTER);
        }
        y += s_px(25, dpi);
    }

    if (has_sec_row) {
        int x = pad_x;
        int rh = s_px(14, dpi);
        if (m.show_avg_fps) {
            wchar_t abuf[32]{};
            if (has_fps_val) swprintf_s(abuf, L"AVG %.0f", fps.avg_fps);
            else wcscpy_s(abuf, L"AVG --");
            int aw = measure_text_w(abuf, font_sm_);
            draw_text_aa(x, y, aw + s_px(4, dpi), rh, abuf, font_sm_,
                         pal.val_primary.r, pal.val_primary.g, pal.val_primary.b, 240, strong_shadow, DT_LEFT | DT_VCENTER);
            x += aw + s_px(10, dpi);
        }
        if (m.show_low_1pct) {
            wchar_t lbuf[32]{};
            if (has_fps_val && fps.low_1pct_fps > 0.1) swprintf_s(lbuf, L"1%% %.0f", fps.low_1pct_fps);
            else wcscpy_s(lbuf, L"1%% --");
            int lw = measure_text_w(lbuf, font_sm_);
            draw_text_aa(x, y, lw + s_px(4, dpi), rh, lbuf, font_sm_,
                         pal.val_primary.r, pal.val_primary.g, pal.val_primary.b, 225, strong_shadow, DT_LEFT | DT_VCENTER);
            x += lw + s_px(10, dpi);
        }
        if (m.show_low_01pct) {
            wchar_t lbuf[32]{};
            if (has_fps_val && fps.low_01pct_fps > 0.1) swprintf_s(lbuf, L"0.1%% %.0f", fps.low_01pct_fps);
            else wcscpy_s(lbuf, L"0.1%% --");
            int lw = measure_text_w(lbuf, font_sm_);
            draw_text_aa(x, y, lw + s_px(4, dpi), rh, lbuf, font_sm_,
                         pal.val_muted.r, pal.val_muted.g, pal.val_muted.b, 225, strong_shadow, DT_LEFT | DT_VCENTER);
            x += lw + s_px(8, dpi);
        }
        if (m.show_api_and_app && !fps.target_name.empty()) {
            int rem = (w - pad_x) - x;
            if (rem > s_px(36, dpi)) {
                std::wstring nm = truncate_wide(fps.target_name, 14);
                draw_text_aa(x, y, rem, rh, nm.c_str(), font_xs_,
                             pal.val_muted.r, pal.val_muted.g, pal.val_muted.b, 215, strong_shadow, DT_RIGHT | DT_VCENTER);
            }
        }
        y += s_px(16, dpi);
    }

    auto draw_kv_row = [&](const wchar_t* label, Rgba lbl_col, const std::wstring& val, Rgba val_col) {
        int lw = s_px(34, dpi);
        int rh = s_px(14, dpi);
        draw_text_aa(pad_x, y, lw, rh, label, font_xs_, lbl_col.r, lbl_col.g, lbl_col.b, 235, strong_shadow, DT_LEFT | DT_VCENTER);
        draw_text_aa(pad_x + lw, y, inner_w - lw, rh, val.c_str(), font_sm_, val_col.r, val_col.g, val_col.b, 245, strong_shadow, DT_LEFT | DT_VCENTER);
        y += s_px(16, dpi);
    };

    if (has_gpu_row) {
        Rgba vc = (t.nvml_available && m.show_gpu_temp)
                      ? temp_color(t.rtx_temp_c, d.thermal_warn_c, pal)
                      : pal.val_primary;
        draw_kv_row(L"GPU", pal.label_gpu, build_gpu_line(t, m), vc);
    }
    if (has_cpu_row) {
        Rgba vc = (t.cpu_temp_available && m.show_cpu_temp)
                      ? temp_color(t.cpu_temp_c, 85.0, pal)
                      : pal.val_primary;
        draw_kv_row(L"CPU", pal.label_cpu, build_cpu_line(t, m), vc);
    }
    if (has_ram_row) {
        draw_kv_row(L"RAM", pal.label_ram, build_ram_line(t), ram_color_rgba(t.ram_used_gb, d.ram_warn_gb, d.ram_critical_gb, pal));
    }
    if (has_sys_row) {
        draw_kv_row(L"SYS", pal.label_sys, build_sys_line(t, m), pal.val_primary);
    }
    if (has_graph_row) {
        int gh = s_px(graph_h, dpi);
        draw_graph(pad_x, y + s_px(2, dpi), inner_w, gh, fps, d.osd.graph_mode, d.osd.theme, true, strong_shadow, dpi);
        y += s_px(graph_h + 4, dpi);
    }
    if (drag_unlocked_) {
        draw_text_aa(pad_x, y, inner_w, s_px(13, dpi), L"Drag to move \u00B7 release to lock",
                     font_xs_, 34, 211, 238, 240, true, DT_CENTER | DT_VCENTER);
    }
}

void FpsOverlay::render_msi(int w, int h, const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi) {
    const ThemePalette& pal = theme_palette(d.osd.theme);
    bool minimal = (d.osd.opacity_pct <= 0);
    uint8_t bg_a = minimal ? 0 : static_cast<uint8_t>(std::lround(std::clamp(d.osd.opacity_pct, 0, 90) * 2.55f));
    bool strong_shadow = minimal || (d.osd.opacity_pct < 35);
    int graph_h = normalize_graph_height_px(d.osd.graph_height_px);

    draw_rounded_bg(w, h, static_cast<float>(s_px(6, dpi)), bg_a, drag_unlocked_, !minimal && d.osd.show_border, d.osd.theme);

    auto rows = build_msi_rows(d, fps, pal);
    int pad_x = s_px(10, dpi);
    int y = s_px(7, dpi);
    int inner_w = w - pad_x * 2;
    if (rows.empty() && !d.osd.metrics.show_graph) {
        draw_text_aa(pad_x, y, inner_w, s_px(18, dpi), L"OSD (no metrics selected)", font_sm_,
                     pal.val_muted.r, pal.val_muted.g, pal.val_muted.b, 220, strong_shadow, DT_CENTER | DT_VCENTER);
        return;
    }

    int col_lbl_w = s_px(42, dpi);
    for (const auto& row : rows) {
        col_lbl_w = (std::max)(col_lbl_w, measure_text_w(row.label.c_str(), font_xs_) + s_px(8, dpi));
    }
    int gap_w = s_px(10, dpi);
    int rh = s_px(15, dpi);

    for (const auto& row : rows) {
        draw_text_aa(pad_x, y, col_lbl_w, rh, row.label.c_str(), font_xs_,
                     row.label_color.r, row.label_color.g, row.label_color.b, 245, strong_shadow, DT_LEFT | DT_VCENTER);
        int x = pad_x + col_lbl_w;
        for (size_t i = 0; i < row.values.size(); ++i) {
            if (i > 0) x += gap_w;
            const auto& seg = row.values[i];
            int sw = measure_text_w(seg.text.c_str(), font_sm_);
            draw_text_aa(x, y, sw + s_px(4, dpi), rh, seg.text.c_str(), font_sm_,
                         seg.color.r, seg.color.g, seg.color.b, 250, strong_shadow, DT_LEFT | DT_VCENTER);
            x += sw;
        }
        y += s_px(16, dpi);
    }

    if (d.osd.metrics.show_graph) {
        int gh = s_px(graph_h, dpi);
        draw_graph(pad_x, y + s_px(4, dpi), inner_w, gh, fps, d.osd.graph_mode, d.osd.theme, true, strong_shadow, dpi);
        y += s_px(graph_h + 6, dpi);
    }
    if (drag_unlocked_) {
        draw_text_aa(pad_x, y, inner_w, s_px(13, dpi), L"Drag to move \u00B7 release to lock",
                     font_xs_, 34, 211, 238, 240, true, DT_CENTER | DT_VCENTER);
    }
}

void FpsOverlay::render_strip(int w, int h, const FpsOverlayData& d, const FpsTelemetry& fps, unsigned int dpi) {
    const ThemePalette& pal = theme_palette(d.osd.theme);
    bool minimal = (d.osd.opacity_pct <= 0);
    uint8_t bg_a = minimal ? 0 : static_cast<uint8_t>(std::lround(std::clamp(d.osd.opacity_pct, 0, 90) * 2.55f));
    bool strong_shadow = minimal || (d.osd.opacity_pct < 35);

    draw_rounded_bg(w, h, h * 0.5f, bg_a, drag_unlocked_, !minimal && d.osd.show_border, d.osd.theme);

    int x = s_px(9, dpi);
    int cy = h / 2;
    Rgba dot = (fps.active || d.preview_mode) ? fps_color(fps.fps, pal) : pal.accent;
    float dr = static_cast<float>(s_px(3, dpi));
    for (int py = cy - s_px(4, dpi); py <= cy + s_px(4, dpi); ++py) {
        for (int px = x; px <= x + s_px(8, dpi); ++px) {
            float dx = px + 0.5f - (x + dr + 0.5f);
            float dy = py + 0.5f - cy;
            float cov = std::clamp(dr + 0.5f - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f);
            if (cov > 0.0f) put_aa_pixel(dib_bits_, dib_w_, dib_h_, px, py, dot, cov);
        }
    }
    x += s_px(12, dpi);

    auto segs = build_strip_segments(d, fps, pal);
    int sep_w = measure_text_w(L"|", font_xs_);
    int rh = s_px(18, dpi);
    int ry = (h - rh) / 2;
    for (size_t i = 0; i < segs.size(); ++i) {
        if (i > 0) {
            x += s_px(5, dpi);
            draw_text_aa(x, ry, sep_w + 2, rh, L"|", font_xs_,
                         pal.separator.r, pal.separator.g, pal.separator.b, pal.separator.a, strong_shadow, DT_CENTER | DT_VCENTER);
            x += sep_w + s_px(5, dpi);
        }
        int sw = measure_text_w(segs[i].text.c_str(), font_sm_);
        draw_text_aa(x, ry, sw + 4, rh, segs[i].text.c_str(), font_sm_,
                     segs[i].color.r, segs[i].color.g, segs[i].color.b, 250, strong_shadow, DT_LEFT | DT_VCENTER);
        x += sw;
    }

    if (d.osd.metrics.show_graph) {
        int gw = s_px(56, dpi);
        int gh = h - s_px(8, dpi);
        int gx = x + s_px(8, dpi);
        draw_graph(gx, s_px(4, dpi), gw, gh, fps, d.osd.graph_mode, d.osd.theme, false, strong_shadow, dpi);
        x = gx + gw;
    }
    if (drag_unlocked_) {
        draw_text_aa(x + s_px(6, dpi), ry, s_px(40, dpi), rh, L"MOVE", font_xs_, 34, 211, 238, 245, true, DT_CENTER | DT_VCENTER);
    }
}

void FpsOverlay::reposition_window(int w, int h, const OsdConfig& osd, bool force_move) {
    if (dragging_) return;
    HWND hw = static_cast<HWND>(hwnd_);
    if (!hw) return;

    POINT ref_pt{cur_x_, cur_y_};
    HMONITOR mon = (osd.corner == "custom" && osd.custom_x >= 0 && osd.custom_y >= 0)
                       ? MonitorFromPoint({osd.custom_x, osd.custom_y}, MONITOR_DEFAULTTONEAREST)
                       : MonitorFromPoint(ref_pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    unsigned int dpi = query_hwnd_dpi(hw);
    int margin = s_px(kScreenMarginPx, dpi);
    int min_x = mi.rcWork.left + margin;
    int max_x = (std::max)(min_x, static_cast<int>(mi.rcWork.right) - w - margin);
    int min_y = mi.rcWork.top + margin;
    int max_y = (std::max)(min_y, static_cast<int>(mi.rcWork.bottom) - h - margin);

    if (osd.corner == "custom" && osd.custom_x >= 0 && osd.custom_y >= 0) {
        cur_x_ = std::clamp(osd.custom_x, min_x, max_x);
        cur_y_ = std::clamp(osd.custom_y, min_y, max_y);
    } else if (osd.corner == "top_right") {
        cur_x_ = max_x;
        cur_y_ = min_y;
    } else if (osd.corner == "bottom_left") {
        cur_x_ = min_x;
        cur_y_ = max_y;
    } else if (osd.corner == "bottom_right") {
        cur_x_ = max_x;
        cur_y_ = max_y;
    } else {
        cur_x_ = min_x;
        cur_y_ = min_y;
    }
    (void)force_move;
}

void FpsOverlay::render_and_present(bool force_move) {
    HWND hw = static_cast<HWND>(hwnd_);
    if (!hw) return;

    unsigned int base_dpi = query_hwnd_dpi(hw);
    unsigned int dpi = effective_dpi_for(base_dpi, data_.osd.scale_pct);
    ensure_fonts(dpi);
    FpsTelemetry fps = resolve_display_fps(data_);
    PaintKey key = compute_paint_key(data_, fps, dpi);
    if (!force_move && has_paint_key_ && key == last_paint_key_) {
        return;
    }

    int w = 220;
    int h = 92;
    bool is_strip = (data_.osd.layout == "strip");
    bool is_msi = (data_.osd.layout == "msi");
    if (is_strip) measure_strip(data_, fps, dpi, w, h);
    else if (is_msi) measure_msi(data_, fps, dpi, w, h);
    else measure_card(data_, fps, dpi, w, h);

    if (!ensure_dib(w, h)) return;
    std::fill_n(dib_bits_, static_cast<size_t>(w) * static_cast<size_t>(h), 0u);

    if (is_strip) render_strip(w, h, data_, fps, dpi);
    else if (is_msi) render_msi(w, h, data_, fps, dpi);
    else render_card(w, h, data_, fps, dpi);

    reposition_window(w, h, data_.osd, force_move);

    HDC screen = GetDC(nullptr);
    POINT pt_dst{cur_x_, cur_y_};
    SIZE sz{w, h};
    POINT pt_src{0, 0};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(hw, screen, &pt_dst, &sz, static_cast<HDC>(mem_dc_), &pt_src, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screen);

    last_paint_key_ = std::move(key);
    has_paint_key_ = true;
}

long long __stdcall FpsOverlay::wnd_proc(void* hwnd_p, unsigned int msg, unsigned long long wp, long long lp) {
    HWND hwnd = static_cast<HWND>(hwnd_p);
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    auto* self = reinterpret_cast<FpsOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_TIMER:
            if (wp == kTimerRefresh && self->visible_) {
                self->render_and_present(false);
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            if (self->drag_unlocked_) {
                POINT pt{};
                GetCursorPos(&pt);
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                self->dragging_ = true;
                self->drag_start_x_ = pt.x;
                self->drag_start_y_ = pt.y;
                self->drag_win_x_ = wr.left;
                self->drag_win_y_ = wr.top;
                SetCapture(hwnd);
                return 0;
            }
            break;
        case WM_MOUSEMOVE:
            if (self->dragging_) {
                POINT pt{};
                GetCursorPos(&pt);
                self->cur_x_ = self->drag_win_x_ + (pt.x - self->drag_start_x_);
                self->cur_y_ = self->drag_win_y_ + (pt.y - self->drag_start_y_);
                SetWindowPos(hwnd, HWND_TOPMOST, self->cur_x_, self->cur_y_, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
                return 0;
            }
            break;
        case WM_LBUTTONUP:
            if (self->dragging_) {
                self->dragging_ = false;
                ReleaseCapture();
                self->data_.osd.corner = "custom";
                self->data_.osd.custom_x = self->cur_x_;
                self->data_.osd.custom_y = self->cur_y_;
                self->drag_unlocked_ = false;
                self->data_.drag_unlocked = false;
                self->apply_click_through_style(true);
                self->has_paint_key_ = false;
                if (self->cb_.on_custom_position_saved) {
                    self->cb_.on_custom_position_saved(self->cur_x_, self->cur_y_);
                }
                if (self->cb_.on_drag_lock_changed) {
                    self->cb_.on_drag_lock_changed(false);
                }
                self->render_and_present(true);
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            self->dragging_ = false;
            return 0;
        case WM_DISPLAYCHANGE:
        case WM_DPICHANGED:
            self->has_paint_key_ = false;
            if (self->visible_) self->render_and_present(true);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace cl
