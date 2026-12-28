#include "daemon/tray_and_hud.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

namespace cl {

namespace {

constexpr UINT kMsgTrayIcon = WM_APP + 1;
constexpr UINT kMsgUpdateUi = WM_APP + 2;
constexpr UINT kMsgShowPermsDialog = WM_APP + 3;
constexpr UINT kMsgSetDockEdge = WM_APP + 4;
constexpr int kHotkeyToggleHud = 1001;
constexpr int kHotkeyToggleFpsOsd = 1002;
constexpr int kHotkeyCycleOsdLayout = 1003;
constexpr int kHotkeyToggleOsdDrag = 1004;
constexpr int kHotkeyResetFpsStats = 1005;
constexpr UINT_PTR kTimerTrimFlash = 3001;

constexpr UINT kMenuToggleHud = 2001;
constexpr UINT kMenuOpenUi = 2002;
constexpr UINT kMenuModeAuto = 2010;
constexpr UINT kMenuModeGaming = 2011;
constexpr UINT kMenuModeAi = 2012;
constexpr UINT kMenuModeEco = 2013;
constexpr UINT kMenuModeManual = 2014;
constexpr UINT kMenuTrimRam = 2020;
constexpr UINT kMenuStopAi = 2021;
constexpr UINT kMenuToggleBg = 2023;
constexpr UINT kMenuToggleAutostart = 2030;
constexpr UINT kMenuInstallElevated = 2031;
constexpr UINT kMenuOpenPermsDlg = 2032;
constexpr UINT kMenuUninstall = 2033;
constexpr UINT kMenuOsdOpenSettings = 2039;
constexpr UINT kMenuOsdToggle = 2040;
constexpr UINT kMenuOsdAutoSwitch = 2041;
constexpr UINT kMenuOsdLayoutCard = 2042;
constexpr UINT kMenuOsdLayoutMsi = 2043;
constexpr UINT kMenuOsdLayoutStrip = 2044;
constexpr UINT kMenuOsdLayoutMinimal = 2045;
constexpr UINT kMenuOsdCornerTL = 2046;
constexpr UINT kMenuOsdCornerTR = 2047;
constexpr UINT kMenuOsdCornerBL = 2048;
constexpr UINT kMenuOsdCornerBR = 2049;
constexpr UINT kMenuOsdUnlockDrag = 2050;
constexpr UINT kMenuOsdOp0 = 2051;
constexpr UINT kMenuOsdOp45 = 2052;
constexpr UINT kMenuOsdOp72 = 2053;
constexpr UINT kMenuOsdOp88 = 2054;
constexpr UINT kMenuOsdGraphFt = 2055;
constexpr UINT kMenuOsdGraphFps = 2056;
constexpr UINT kMenuOsdPreview = 2057;
constexpr UINT kMenuOsdResetStats = 2058;
constexpr UINT kMenuOsdMetricGpuBasic = 2060;
constexpr UINT kMenuOsdMetricGpuAdv = 2061;
constexpr UINT kMenuOsdMetricCpu = 2062;
constexpr UINT kMenuOsdMetricRam = 2063;
constexpr UINT kMenuOsdMetricLow01 = 2064;
constexpr UINT kMenuOsdMetricGraph = 2065;
constexpr UINT kMenuOsdPresetFpsOnly = 2066;
constexpr UINT kMenuOsdPresetMsiFull = 2067;
constexpr UINT kMenuQuit = 2099;

constexpr UINT kHudMenuTop = 2101;
constexpr UINT kHudMenuBottom = 2102;
constexpr UINT kHudMenuLeft = 2103;
constexpr UINT kHudMenuRight = 2104;
constexpr UINT kHudMenuHide = 2105;
constexpr UINT kHudMenuOpenUi = 2106;

// Base dimensions at 96 DPI
constexpr int kHudHorizWidth = 960;
constexpr int kHudHorizHeight = 34;
constexpr int kHudVertWidth = 104;
constexpr int kHudVertHeight = 436;

using GetDpiForWindowFn = UINT(WINAPI*)(HWND);

UINT query_window_dpi(HWND hwnd) {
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

bool is_vertical_edge(HudDockEdge edge) {
    return edge == HudDockEdge::Left || edge == HudDockEdge::Right;
}

double compute_ram_pct(const TelemetrySnapshot& t) {
    double pct = t.ram_used_pct;
    if (pct <= 0.0 && t.ram_total_gb > 0.0) {
        pct = (t.ram_used_gb / t.ram_total_gb) * 100.0;
    }
    return pct;
}

COLORREF cpu_temp_rgb(double temp_c) {
    if (temp_c >= 85.0) return RGB(248, 113, 113); // Red
    if (temp_c >= 75.0) return RGB(250, 204, 21);  // Yellow
    return RGB(226, 232, 240);                     // Light slate
}

COLORREF ram_rgb(const HudState& s) {
    if (s.telemetry.ram_used_gb < s.ram_warn_gb) return RGB(74, 222, 128);
    if (s.telemetry.ram_used_gb < s.ram_critical_gb) return RGB(250, 204, 21);
    return RGB(248, 113, 113);
}

void resolve_mode_style(const HudState& s, COLORREF& mode_bg, COLORREF& mode_border, const wchar_t*& mode_txt) {
    mode_bg = RGB(22, 163, 74);
    mode_border = RGB(134, 239, 172);
    mode_txt = L"AUTO";
    if (s.mode == OperatingMode::ManualPause) {
        mode_bg = RGB(71, 85, 105);
        mode_border = RGB(148, 163, 184);
        mode_txt = L"MANUAL";
    } else if (s.self_shed) {
        mode_bg = RGB(194, 65, 12);
        mode_border = RGB(251, 146, 60);
        mode_txt = L"SHED";
    } else if (s.mode == OperatingMode::Gaming) {
        mode_bg = RGB(234, 88, 12);
        mode_border = RGB(253, 186, 116);
        mode_txt = L"GAMING";
    } else if (s.mode == OperatingMode::AiCoding) {
        mode_bg = RGB(147, 51, 234);
        mode_border = RGB(216, 180, 254);
        mode_txt = L"AI WORK";
    } else if (s.mode == OperatingMode::Eco) {
        mode_bg = RGB(8, 145, 178);
        mode_border = RGB(103, 232, 249);
        mode_txt = L"ECO";
    }
}

struct ButtonRect {
    RECT rc;
    int id;
};

// Hitboxes computed in paint_hud / handle_hud_click
enum HudBtnId {
    BTN_NONE = 0,
    BTN_MODE,
    BTN_GAME,
    BTN_AI,
    BTN_TRIM,
    BTN_BG,
    BTN_PENDING,
    BTN_UI
};

ButtonRect g_hud_buttons[7]{};
TrayAndHud* g_instance = nullptr;

HICON create_colored_dot_icon(COLORREF color) {
    constexpr int S = 16;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = S;
    bi.bV5Height = -S;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hcolor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hcolor || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    auto* px = static_cast<uint32_t*>(bits);
    uint8_t r = GetRValue(color), g = GetGValue(color), b = GetBValue(color);
    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            double dx = x - 7.5;
            double dy = y - 7.5;
            double dist = std::sqrt(dx * dx + dy * dy);
            if (dist <= 6.2) {
                px[y * S + x] = (0xFFu << 24) | (r << 16) | (g << 8) | b;
            } else if (dist <= 7.2) {
                px[y * S + x] = (0xCCu << 24) | (0x18u << 16) | (0x1Au << 8) | 0x20u;
            } else {
                px[y * S + x] = 0;
            }
        }
    }
    HBITMAP hmask = CreateBitmap(S, S, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = hmask;
    ii.hbmColor = hcolor;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(hmask);
    DeleteObject(hcolor);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

int icon_state_from_hud(const HudState& s) {
    // 0=Green Auto, 1=Purple AI, 2=Orange Gaming/Shed, 3=Yellow Pending, 4=Gray Manual, 5=Cyan Eco
    if (s.mode == OperatingMode::ManualPause) return 4;
    if (s.pending_count > 0) return 3;
    if (s.self_shed || s.mode == OperatingMode::Gaming) return 2;
    if (s.telemetry.ai_running || s.mode == OperatingMode::AiCoding) return 1;
    if (s.mode == OperatingMode::Eco) return 5;
    return 0;
}

COLORREF icon_color_for_state(int st) {
    switch (st) {
        case 1: return RGB(168, 85, 247);  // Purple AI Work
        case 2: return RGB(249, 115, 22);  // Orange Gaming/Shed
        case 3: return RGB(234, 179, 8);   // Yellow Pending
        case 4: return RGB(148, 163, 184); // Gray Manual
        case 5: return RGB(6, 182, 212);   // Cyan Eco
        default: return RGB(34, 197, 94);  // Green Auto
    }
}

void draw_pill(HDC hdc, RECT rc, COLORREF bg, COLORREF border, const wchar_t* text, COLORREF fg, HFONT font, int radius, int btn_slot = -1, int btn_id = BTN_NONE) {
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_br = SelectObject(hdc, br);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);
    SetTextColor(hdc, fg);
    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ old_font = SelectObject(hdc, font);
    DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(hdc, old_font);
    if (btn_slot >= 0 && btn_slot < 7) {
        g_hud_buttons[btn_slot] = {rc, btn_id};
    }
}

void draw_card_box(HDC hdc, RECT rc, COLORREF bg, COLORREF border, int radius) {
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_br = SelectObject(hdc, br);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, old_br);
    SelectObject(hdc, old_pen);
    DeleteObject(br);
    DeleteObject(pen);
}

} // namespace

HudDockEdge dock_edge_from_string(const std::string& s) {
    std::string lower = win::to_lower_ascii(s);
    if (lower == "bottom") return HudDockEdge::Bottom;
    if (lower == "left") return HudDockEdge::Left;
    if (lower == "right") return HudDockEdge::Right;
    return HudDockEdge::Top;
}

const char* dock_edge_to_string(HudDockEdge edge) {
    switch (edge) {
        case HudDockEdge::Bottom: return "bottom";
        case HudDockEdge::Left: return "left";
        case HudDockEdge::Right: return "right";
        case HudDockEdge::Top:
        default: return "top";
    }
}

TrayAndHud::~TrayAndHud() {
    if (perms_hwnd_) {
        HWND pw = static_cast<HWND>(perms_hwnd_);
        perms_handled_ = true;
        DestroyWindow(pw);
        perms_hwnd_ = nullptr;
    }
    destroy_perms_fonts();
    destroy_hud_fonts();
    if (tray_hwnd_) {
        HWND hw = static_cast<HWND>(tray_hwnd_);
        UnregisterHotKey(hw, kHotkeyToggleHud);
        UnregisterHotKey(hw, kHotkeyToggleFpsOsd);
        UnregisterHotKey(hw, kHotkeyCycleOsdLayout);
        UnregisterHotKey(hw, kHotkeyToggleOsdDrag);
        UnregisterHotKey(hw, kHotkeyResetFpsStats);
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hw;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        DestroyWindow(hw);
        tray_hwnd_ = nullptr;
    }
    if (hud_hwnd_) {
        DestroyWindow(static_cast<HWND>(hud_hwnd_));
        hud_hwnd_ = nullptr;
    }
    if (current_icon_) {
        DestroyIcon(static_cast<HICON>(current_icon_));
        current_icon_ = nullptr;
    }
    g_instance = nullptr;
}

void TrayAndHud::destroy_hud_fonts() {
    if (hud_font_) {
        DeleteObject(static_cast<HFONT>(hud_font_));
        hud_font_ = nullptr;
    }
    if (hud_small_font_) {
        DeleteObject(static_cast<HFONT>(hud_small_font_));
        hud_small_font_ = nullptr;
    }
    hud_font_dpi_ = 0;
}

void TrayAndHud::ensure_hud_fonts() {
    UINT dpi = query_window_dpi(static_cast<HWND>(hud_hwnd_));
    if (hud_font_ && hud_small_font_ && hud_font_dpi_ == dpi) {
        return;
    }
    destroy_hud_fonts();
    hud_font_ = CreateFontW(MulDiv(13, static_cast<int>(dpi), 96), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    hud_small_font_ = CreateFontW(MulDiv(11, static_cast<int>(dpi), 96), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    hud_font_dpi_ = dpi;
}

void TrayAndHud::destroy_perms_fonts() {
    if (perms_font_title_) {
        DeleteObject(static_cast<HFONT>(perms_font_title_));
        perms_font_title_ = nullptr;
    }
    if (perms_font_body_) {
        DeleteObject(static_cast<HFONT>(perms_font_body_));
        perms_font_body_ = nullptr;
    }
}

TrayAndHud::HudPaintKey TrayAndHud::compute_hud_paint_key(const HudState& s) const {
    HudPaintKey k;
    k.mode = s.mode;
    k.self_shed = s.self_shed;
    k.pending_count = s.pending_count;
    k.bg_paused = s.bg_paused;
    k.nvml_available = s.telemetry.nvml_available;
    k.cpu_temp_available = s.telemetry.cpu_temp_available;
    k.ram_is_flex_dual = s.ram_is_flex_dual && (s.ram_dual_channel_limit_gb > 1.0);
    k.ram_dual_ch = k.ram_is_flex_dual && (s.telemetry.ram_used_gb < s.ram_dual_channel_limit_gb);
    if (s.telemetry.ram_used_gb < s.ram_warn_gb) k.ram_color_bucket = 0;
    else if (s.telemetry.ram_used_gb < s.ram_critical_gb) k.ram_color_bucket = 1;
    else k.ram_color_bucket = 2;
    k.gpu_hot = (s.telemetry.rtx_temp_c >= s.thermal_warn_c);
    k.cpu_pct = static_cast<int>(std::llround(s.telemetry.cpu_pct));
    k.cpu_temp_c = static_cast<int>(std::llround(s.telemetry.cpu_temp_c));
    k.ram_used_tenths = static_cast<int>(std::llround(s.telemetry.ram_used_gb * 10.0));
    k.ram_total_tenths = static_cast<int>(std::llround(s.telemetry.ram_total_gb * 10.0));
    k.ram_pct = static_cast<int>(std::llround(compute_ram_pct(s.telemetry)));
    k.rtx_temp_c = static_cast<int>(std::llround(s.telemetry.rtx_temp_c));
    k.rtx_vram_used_mb = static_cast<int>(std::llround(s.telemetry.rtx_vram_used_mb / 102.4));
    k.rtx_vram_total_mb = static_cast<int>(std::llround(s.telemetry.rtx_vram_total_mb / 102.4));
    k.rtx_power_w = static_cast<int>(std::llround(s.telemetry.rtx_power_w));
    k.trim_flashing = (win::now_epoch_ms() < trim_flash_until_ms_);
    k.fps_active = s.telemetry.fps.active;
    k.fps_int = s.telemetry.fps.active ? static_cast<int>(std::llround(s.telemetry.fps.fps)) : -1;
    k.edge = dock_edge_;
    return k;
}

int TrayAndHud::scale_px(int px) const {
    UINT dpi = query_window_dpi(static_cast<HWND>(hud_hwnd_));
    return MulDiv(px, static_cast<int>(dpi), 96);
}

bool TrayAndHud::init(void* hinstance, TrayCallbacks callbacks,
                      const std::string& initial_edge, int initial_x, int initial_y) {
    hinstance_ = hinstance ? hinstance : GetModuleHandleW(nullptr);
    cb_ = std::move(callbacks);
    g_instance = this;
    dock_edge_ = dock_edge_from_string(initial_edge);
    HINSTANCE hi = static_cast<HINSTANCE>(hinstance_);

    // Hidden message-only window for tray icon and Ctrl+Alt+H hotkey
    WNDCLASSW tc{};
    tc.lpfnWndProc = reinterpret_cast<WNDPROC>(&TrayAndHud::tray_wnd_proc);
    tc.hInstance = hi;
    tc.lpszClassName = L"ControlLocalTrayWnd";
    RegisterClassW(&tc);

    HWND th = CreateWindowExW(0, tc.lpszClassName, L"ControlLocalTray", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hi, nullptr);
    if (!th) return false;
    tray_hwnd_ = th;

    RegisterHotKey(th, kHotkeyToggleHud, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'H');
    RegisterHotKey(th, kHotkeyToggleFpsOsd, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'F');
    RegisterHotKey(th, kHotkeyCycleOsdLayout, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'G');
    RegisterHotKey(th, kHotkeyToggleOsdDrag, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'F');
    RegisterHotKey(th, kHotkeyResetFpsStats, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'R');

    // Add tray icon
    HICON ico = create_colored_dot_icon(icon_color_for_state(0));
    current_icon_ = ico;
    last_icon_state_ = 0;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = th;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = kMsgTrayIcon;
    nid.hIcon = ico;
    wcscpy_s(nid.szTip, L"Control Local \u2014 Auto");
    Shell_NotifyIconW(NIM_ADD, &nid);

    // Mini Hardware Bar (pure Win32 layered topmost tool window, 0 dGPU VRAM)
    WNDCLASSW hc{};
    hc.lpfnWndProc = reinterpret_cast<WNDPROC>(&TrayAndHud::hud_wnd_proc);
    hc.hInstance = hi;
    hc.lpszClassName = L"ControlLocalHudBar";
    hc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&hc);

    bool vert = is_vertical_edge(dock_edge_);
    hud_w_ = scale_px(vert ? kHudVertWidth : kHudHorizWidth);
    hud_h_ = scale_px(vert ? kHudVertHeight : kHudHorizHeight);

    HWND hh = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        hc.lpszClassName,
        L"Control Local Bar",
        WS_POPUP,
        0, 0, hud_w_, hud_h_,
        nullptr, nullptr, hi, nullptr);
    if (!hh) return false;
    hud_hwnd_ = hh;

    // 70% alpha when idle
    SetLayeredWindowAttributes(hh, 0, 179, LWA_ALPHA);
    apply_dock_geometry(dock_edge_, initial_x, initial_y, false);
    ShowWindow(hh, SW_SHOWNOACTIVATE);
    UpdateWindow(hh);

    FpsOverlayCallbacks ocb;
    ocb.on_custom_position_saved = [this](int x, int y) {
        OsdConfig updated;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            state_.osd.corner = "custom";
            state_.osd.custom_x = x;
            state_.osd.custom_y = y;
            state_.fps_osd_drag_unlocked = false;
            updated = state_.osd;
        }
        if (cb_.on_update_osd_config) cb_.on_update_osd_config(updated);
    };
    ocb.on_drag_lock_changed = [this](bool unlocked) {
        {
            std::lock_guard<std::mutex> lk(mtx_);
            state_.fps_osd_drag_unlocked = unlocked;
        }
        if (cb_.on_osd_drag_lock_changed) cb_.on_osd_drag_lock_changed(unlocked);
    };
    ocb.on_sample_fps = [this](int64_t now_ms) -> FpsTelemetry {
        if (cb_.on_sample_fps) return cb_.on_sample_fps(now_ms);
        std::lock_guard<std::mutex> lk(mtx_);
        return state_.telemetry.fps;
    };
    fps_overlay_.init(hi, std::move(ocb));
    return true;
}

void TrayAndHud::update_state(const HudState& state) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        state_ = state;
    }
    if (tray_hwnd_) {
        PostMessageW(static_cast<HWND>(tray_hwnd_), kMsgUpdateUi, 0, 0);
    }
}

void TrayAndHud::set_hud_visible(bool visible) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        user_wants_hud_ = visible;
        state_.hud_visible = visible;
    }
    if (tray_hwnd_) PostMessageW(static_cast<HWND>(tray_hwnd_), kMsgUpdateUi, 0, 0);
}

void TrayAndHud::set_dock_edge(const std::string& edge) {
    HudDockEdge e = dock_edge_from_string(edge);
    if (tray_hwnd_) {
        PostMessageW(static_cast<HWND>(tray_hwnd_), kMsgSetDockEdge, static_cast<WPARAM>(e), 0);
    }
}

void TrayAndHud::toggle_hud() {
    bool next = false;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        user_wants_hud_ = !user_wants_hud_;
        state_.hud_visible = user_wants_hud_;
        next = user_wants_hud_;
    }
    (void)next;
    if (tray_hwnd_) PostMessageW(static_cast<HWND>(tray_hwnd_), kMsgUpdateUi, 0, 0);
}

bool TrayAndHud::is_hud_visible() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return user_wants_hud_;
}

void TrayAndHud::show_notification(const std::string& title, const std::string& text) {
    if (!tray_hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = static_cast<HWND>(tray_hwnd_);
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    wcsncpy_s(nid.szInfoTitle, win::utf8_to_wide(title).c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, win::utf8_to_wide(text).c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayAndHud::schedule_first_run_dialog() {
    if (tray_hwnd_) {
        PostMessageW(static_cast<HWND>(tray_hwnd_), kMsgShowPermsDialog, 1, 0);
    }
}

void TrayAndHud::open_permissions_dialog() {
    if (tray_hwnd_) {
        PostMessageW(static_cast<HWND>(tray_hwnd_), kMsgShowPermsDialog, 0, 0);
    }
}

int TrayAndHud::run_message_loop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (perms_hwnd_ && IsDialogMessageW(static_cast<HWND>(perms_hwnd_), &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void TrayAndHud::request_quit() {
    if (tray_hwnd_) {
        PostMessageW(static_cast<HWND>(tray_hwnd_), WM_CLOSE, 0, 0);
    }
}

void TrayAndHud::update_tray_icon() {
    if (!tray_hwnd_) return;
    HudState s;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        s = state_;
    }
    int st = icon_state_from_hud(s);
    std::wstring tip = L"Control Local \u2014 " + win::utf8_to_wide(mode_display_name(s.mode));
    if (s.self_shed) tip += L" [SHED]";
    if (s.pending_count > 0) tip += L" [" + std::to_wstring(s.pending_count) + L" pending]";

    bool icon_changed = (st != last_icon_state_);
    bool tip_changed = (tip != last_tray_tip_);
    if (!icon_changed && !tip_changed) return;

    HICON old_ico = nullptr;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = static_cast<HWND>(tray_hwnd_);
    nid.uID = 1;
    nid.uFlags = NIF_TIP | (icon_changed ? NIF_ICON : 0);

    if (icon_changed) {
        old_ico = static_cast<HICON>(current_icon_);
        HICON new_ico = create_colored_dot_icon(icon_color_for_state(st));
        current_icon_ = new_ico;
        last_icon_state_ = st;
        nid.hIcon = new_ico;
    }
    last_tray_tip_ = tip;
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
    if (old_ico) DestroyIcon(old_ico);
}

void TrayAndHud::apply_hud_visibility() {
    if (!hud_hwnd_) return;
    HudState s;
    bool wants = true;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        s = state_;
        wants = user_wants_hud_;
    }
    bool hide_fs = s.auto_hide_fullscreen && (s.telemetry.is_exclusive_fullscreen || s.telemetry.is_fullscreen);
    HWND hh = static_cast<HWND>(hud_hwnd_);
    if (wants && !hide_fs && !s.suppressed_by_gaming_osd) {
        if (!IsWindowVisible(hh)) {
            RECT wr{};
            GetWindowRect(hh, &wr);
            apply_dock_geometry(dock_edge_, wr.left, wr.top, false);
            SetWindowPos(hh, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            InvalidateRect(hh, nullptr, FALSE);
        }
    } else {
        if (IsWindowVisible(hh)) {
            ShowWindow(hh, SW_HIDE);
            if (!s.suppressed_by_gaming_osd) EmptyWorkingSet(GetCurrentProcess());
        }
    }
}

void TrayAndHud::apply_fps_overlay_state() {
    FpsOverlayData od;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        od.telemetry = state_.telemetry;
        od.osd = state_.osd;
        od.ram_warn_gb = state_.ram_warn_gb;
        od.ram_critical_gb = state_.ram_critical_gb;
        od.thermal_warn_c = state_.thermal_warn_c;
        od.visible = state_.fps_osd_visible;
        od.preview_mode = state_.fps_osd_preview;
        od.drag_unlocked = state_.fps_osd_drag_unlocked;
    }
    fps_overlay_.update(od);
}

void TrayAndHud::show_tray_menu() {
    HWND th = static_cast<HWND>(tray_hwnd_);
    if (!th) return;
    HudState s;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        s = state_;
    }
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kMenuToggleHud, L"Hi\u1EC7n / \u1EA8n Hardware Bar (Ctrl+Alt+H)");
    AppendMenuW(menu, MF_STRING, kMenuOpenUi, L"M\u1EDF Full UI");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU osd_menu = CreatePopupMenu();
    if (osd_menu) {
        AppendMenuW(osd_menu, MF_STRING, kMenuOsdOpenSettings,
                    L"M\u1EDF C\u00E0i \u0111\u1EB7t Gaming OSD (Ki\u1EC3u MSI)...");
        AppendMenuW(osd_menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(osd_menu, MF_STRING | (s.fps_osd_visible ? MF_CHECKED : 0), kMenuOsdToggle,
                    L"B\u1EADt/T\u1EAFt (Ctrl+Alt+F)");
        AppendMenuW(osd_menu, MF_STRING | (s.osd.auto_switch_on_game ? MF_CHECKED : 0), kMenuOsdAutoSwitch,
                    L"T\u1EF1 chuy\u1EC3n khi v\u00E0o/tho\u00E1t game");
        AppendMenuW(osd_menu, MF_SEPARATOR, 0, nullptr);

        HMENU metrics_menu = CreatePopupMenu();
        if (metrics_menu) {
            const auto& m = s.osd.metrics;
            bool gpu_basic = m.show_gpu_util && m.show_gpu_temp;
            bool gpu_adv = m.show_gpu_vram && m.show_gpu_power && m.show_gpu_clock;
            bool cpu_all = m.show_cpu_util && m.show_cpu_temp && m.show_cpu_clock;
            AppendMenuW(metrics_menu, MF_STRING | (gpu_basic ? MF_CHECKED : 0), kMenuOsdMetricGpuBasic, L"GPU % & \u00B0C");
            AppendMenuW(metrics_menu, MF_STRING | (gpu_adv ? MF_CHECKED : 0), kMenuOsdMetricGpuAdv, L"GPU VRAM & W/MHz");
            AppendMenuW(metrics_menu, MF_STRING | (cpu_all ? MF_CHECKED : 0), kMenuOsdMetricCpu, L"CPU % & \u00B0C & GHz");
            AppendMenuW(metrics_menu, MF_STRING | (m.show_ram ? MF_CHECKED : 0), kMenuOsdMetricRam, L"RAM");
            AppendMenuW(metrics_menu, MF_STRING | (m.show_low_01pct ? MF_CHECKED : 0), kMenuOsdMetricLow01, L"0.1% Low");
            AppendMenuW(metrics_menu, MF_STRING | (m.show_graph ? MF_CHECKED : 0), kMenuOsdMetricGraph, L"Bi\u1EC3u \u0111\u1ED3");
            AppendMenuW(metrics_menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(metrics_menu, MF_STRING, kMenuOsdPresetFpsOnly, L"M\u1EB7c \u0111\u1ECBnh Ch\u1EC9 FPS");
            AppendMenuW(metrics_menu, MF_STRING, kMenuOsdPresetMsiFull, L"MSI \u0110\u1EA7y \u0111\u1EE7");
            AppendMenuW(osd_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(metrics_menu), L"Ch\u1ECDn ch\u1EC9 s\u1ED1 nhanh");
        }

        HMENU lay_menu = CreatePopupMenu();
        if (lay_menu) {
            AppendMenuW(lay_menu, MF_STRING | (s.osd.layout == "card" ? MF_CHECKED : 0), kMenuOsdLayoutCard, L"Th\u1EBB k\u00EDnh t\u1ED1i");
            AppendMenuW(lay_menu, MF_STRING | (s.osd.layout == "msi" ? MF_CHECKED : 0), kMenuOsdLayoutMsi, L"B\u1EA3ng d\u1ECDc ki\u1EC3u MSI");
            AppendMenuW(lay_menu, MF_STRING | (s.osd.layout == "strip" ? MF_CHECKED : 0), kMenuOsdLayoutStrip, L"Thanh si\u00EAu m\u1EA3nh");
            AppendMenuW(lay_menu, MF_STRING | (s.osd.layout == "minimal" ? MF_CHECKED : 0), kMenuOsdLayoutMinimal, L"Trong su\u1ED1t 0%");
            AppendMenuW(osd_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(lay_menu), L"Ki\u1EC3u hi\u1EC3n th\u1ECB");
        }

        HMENU pos_menu = CreatePopupMenu();
        if (pos_menu) {
            AppendMenuW(pos_menu, MF_STRING | (s.osd.corner == "top_left" ? MF_CHECKED : 0), kMenuOsdCornerTL, L"Tr\u00EAn - Tr\u00E1i");
            AppendMenuW(pos_menu, MF_STRING | (s.osd.corner == "top_right" ? MF_CHECKED : 0), kMenuOsdCornerTR, L"Tr\u00EAn - Ph\u1EA3i");
            AppendMenuW(pos_menu, MF_STRING | (s.osd.corner == "bottom_left" ? MF_CHECKED : 0), kMenuOsdCornerBL, L"D\u01B0\u1EDBi - Tr\u00E1i");
            AppendMenuW(pos_menu, MF_STRING | (s.osd.corner == "bottom_right" ? MF_CHECKED : 0), kMenuOsdCornerBR, L"D\u01B0\u1EDBi - Ph\u1EA3i");
            AppendMenuW(pos_menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(pos_menu, MF_STRING | (s.fps_osd_drag_unlocked ? MF_CHECKED : 0), kMenuOsdUnlockDrag,
                        L"M\u1EDF kh\u00F3a k\u00E9o (Ctrl+Alt+Shift+F)");
            AppendMenuW(osd_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(pos_menu), L"V\u1ECB tr\u00ED");
        }

        HMENU op_menu = CreatePopupMenu();
        if (op_menu) {
            AppendMenuW(op_menu, MF_STRING | (s.osd.opacity_pct == 0 ? MF_CHECKED : 0), kMenuOsdOp0, L"0%");
            AppendMenuW(op_menu, MF_STRING | (s.osd.opacity_pct == 45 ? MF_CHECKED : 0), kMenuOsdOp45, L"45%");
            AppendMenuW(op_menu, MF_STRING | (s.osd.opacity_pct == 72 ? MF_CHECKED : 0), kMenuOsdOp72, L"72%");
            AppendMenuW(op_menu, MF_STRING | (s.osd.opacity_pct == 88 ? MF_CHECKED : 0), kMenuOsdOp88, L"88%");
            AppendMenuW(osd_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(op_menu), L"\u0110\u1ED9 m\u1EDD");
        }

        HMENU gr_menu = CreatePopupMenu();
        if (gr_menu) {
            AppendMenuW(gr_menu, MF_STRING | (s.osd.graph_mode != "fps" ? MF_CHECKED : 0), kMenuOsdGraphFt, L"Frametime (ms)");
            AppendMenuW(gr_menu, MF_STRING | (s.osd.graph_mode == "fps" ? MF_CHECKED : 0), kMenuOsdGraphFps, L"FPS");
            AppendMenuW(osd_menu, MF_POPUP, reinterpret_cast<UINT_PTR>(gr_menu), L"Bi\u1EC3u \u0111\u1ED3");
        }

        AppendMenuW(osd_menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(osd_menu, MF_STRING, kMenuOsdPreview, L"Xem tr\u01B0\u1EDBc 30s");
        AppendMenuW(osd_menu, MF_STRING, kMenuOsdResetStats, L"Reset Avg/1% Low (Ctrl+Alt+R)");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(osd_menu), L"Gaming OSD & FPS");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::Auto ? MF_CHECKED : 0), kMenuModeAuto, L"Ch\u1EBF \u0111\u1ED9: Auto");
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::Gaming ? MF_CHECKED : 0), kMenuModeGaming, L"Ch\u1EBF \u0111\u1ED9: Gaming");
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::AiCoding ? MF_CHECKED : 0), kMenuModeAi, L"Ch\u1EBF \u0111\u1ED9: AI Work");
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::Eco ? MF_CHECKED : 0), kMenuModeEco, L"Ch\u1EBF \u0111\u1ED9: Eco");
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::ManualPause ? MF_CHECKED : 0), kMenuModeManual, L"Ch\u1EBF \u0111\u1ED9: Manual");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuTrimRam, L"D\u1ECDn RAM ngay");
    if (s.ai_configured || s.telemetry.ai_running) {
        AppendMenuW(menu, MF_STRING, kMenuStopAi, L"T\u1EAFt nhanh Local AI");
    }
    AppendMenuW(menu, MF_STRING, kMenuToggleBg, s.bg_paused ? L"Kh\u00F4i ph\u1EE5c App ch\u1EA1y n\u1EC1n" : L"T\u1EA1m d\u1EEBng App ch\u1EA1y n\u1EC1n");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU sys_menu = CreatePopupMenu();
    if (sys_menu) {
        AppendMenuW(sys_menu, MF_STRING | (s.autostart_enabled ? MF_CHECKED : 0), kMenuToggleAutostart,
                    L"T\u1EF1 ch\u1EA1y n\u1EC1n c\u00F9ng Windows");
        AppendMenuW(sys_menu, MF_STRING | (s.elevated_installed ? MF_CHECKED : 0), kMenuInstallElevated,
                    L"C\u1EA5p quy\u1EC1n Admin (Qu\u00E9t s\u00E2u & Standby)");
        AppendMenuW(sys_menu, MF_STRING, kMenuOpenPermsDlg,
                    L"M\u1EDF h\u1ED9p tho\u1EA1i C\u1EA5p quy\u1EC1n...");
        AppendMenuW(sys_menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(sys_menu, MF_STRING, kMenuUninstall,
                    L"G\u1EE1 c\u00E0i \u0111\u1EB7t ho\u00E0n to\u00E0n...");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sys_menu),
                    L"Quy\u1EC1n & H\u1EC7 th\u1ED1ng");
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Tho\u00E1t");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(th);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, th, nullptr);
    PostMessageW(th, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void TrayAndHud::show_hud_context_menu() {
    HWND hh = static_cast<HWND>(hud_hwnd_);
    if (!hh) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING | (dock_edge_ == HudDockEdge::Top ? MF_CHECKED : 0), kHudMenuTop, L"Ghim c\u1EA1nh Tr\u00EAn");
    AppendMenuW(menu, MF_STRING | (dock_edge_ == HudDockEdge::Bottom ? MF_CHECKED : 0), kHudMenuBottom, L"Ghim c\u1EA1nh D\u01B0\u1EDBi");
    AppendMenuW(menu, MF_STRING | (dock_edge_ == HudDockEdge::Left ? MF_CHECKED : 0), kHudMenuLeft, L"Ghim c\u1EA1nh Tr\u00E1i (D\u1ECDc)");
    AppendMenuW(menu, MF_STRING | (dock_edge_ == HudDockEdge::Right ? MF_CHECKED : 0), kHudMenuRight, L"Ghim c\u1EA1nh Ph\u1EA3i (D\u1ECDc)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kHudMenuHide, L"\u1EA8n thanh (Ctrl+Alt+H)");
    AppendMenuW(menu, MF_STRING, kHudMenuOpenUi, L"M\u1EDF Dashboard");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hh);
    UINT cmd = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, hh, nullptr);
    PostMessageW(hh, WM_NULL, 0, 0);
    DestroyMenu(menu);

    RECT wr{};
    GetWindowRect(hh, &wr);
    switch (cmd) {
        case kHudMenuTop:    apply_dock_geometry(HudDockEdge::Top, -1, -1, true); break;
        case kHudMenuBottom: apply_dock_geometry(HudDockEdge::Bottom, -1, -1, true); break;
        case kHudMenuLeft:   apply_dock_geometry(HudDockEdge::Left, -1, -1, true); break;
        case kHudMenuRight:  apply_dock_geometry(HudDockEdge::Right, -1, -1, true); break;
        case kHudMenuHide:   set_hud_visible(false); break;
        case kHudMenuOpenUi:
            if (cb_.on_open_ui) cb_.on_open_ui();
            break;
        default: break;
    }
}

void TrayAndHud::paint_hud_horizontal(void* mem_dc, int w, int h, const HudState& s, void* font_p) {
    HDC mem = static_cast<HDC>(mem_dc);
    HFONT font = static_cast<HFONT>(font_p);
    int pill_top = scale_px(5);
    int pill_bot = h - scale_px(5);
    int pill_rad = scale_px(6);

    int x = scale_px(8);

    // Mode pill (width 78)
    COLORREF mode_bg = 0;
    COLORREF mode_border = 0;
    const wchar_t* mode_txt = L"AUTO";
    resolve_mode_style(s, mode_bg, mode_border, mode_txt);
    draw_pill(mem, {x, pill_top, x + scale_px(78), pill_bot}, mode_bg, mode_border, mode_txt, RGB(248, 250, 252), font, pill_rad, 0, BTN_MODE);
    x += scale_px(86); // 78 + 8

    // CPU metric (width 106)
    wchar_t buf[128]{};
    if (s.telemetry.cpu_temp_available) {
        swprintf_s(buf, L"CPU %2.0f%% %.0f\u00B0C", s.telemetry.cpu_pct, s.telemetry.cpu_temp_c);
        SetTextColor(mem, cpu_temp_rgb(s.telemetry.cpu_temp_c));
    } else {
        swprintf_s(buf, L"CPU %2.0f%%", s.telemetry.cpu_pct);
        SetTextColor(mem, RGB(226, 232, 240));
    }
    RECT r_cpu = {x, 0, x + scale_px(106), h};
    DrawTextW(mem, buf, -1, &r_cpu, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    x += scale_px(112); // 106 + 6

    // RAM metric (width 162)
    COLORREF ram_col = ram_rgb(s);
    if (s.ram_is_flex_dual && s.ram_dual_channel_limit_gb > 1.0) {
        const wchar_t* ch_tag = (s.telemetry.ram_used_gb < s.ram_dual_channel_limit_gb) ? L"Dual" : L"Single";
        swprintf_s(buf, L"RAM %.1f/%.1fG (%s)", s.telemetry.ram_used_gb, s.telemetry.ram_total_gb, ch_tag);
    } else {
        swprintf_s(buf, L"RAM %.1f/%.1fG (%.0f%%)", s.telemetry.ram_used_gb, s.telemetry.ram_total_gb, compute_ram_pct(s.telemetry));
    }
    SetTextColor(mem, ram_col);
    RECT r_ram = {x, 0, x + scale_px(162), h};
    DrawTextW(mem, buf, -1, &r_ram, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    x += scale_px(168); // 162 + 6

    // GPU metric (width 196)
    COLORREF gpu_col = (s.telemetry.rtx_temp_c >= s.thermal_warn_c) ? RGB(248, 113, 113) : RGB(196, 181, 253);
    if (s.telemetry.nvml_available) {
        if (s.telemetry.fps.active) {
            swprintf_s(buf, L"GPU %.0f\u00B0C %.1f/%.1fG",
                       s.telemetry.rtx_temp_c,
                       s.telemetry.rtx_vram_used_mb / 1024.0,
                       s.telemetry.rtx_vram_total_mb / 1024.0);
        } else {
            swprintf_s(buf, L"GPU %.0f\u00B0C %.1f/%.1fG %.0fW",
                       s.telemetry.rtx_temp_c,
                       s.telemetry.rtx_vram_used_mb / 1024.0,
                       s.telemetry.rtx_vram_total_mb / 1024.0,
                       s.telemetry.rtx_power_w);
        }
    } else {
        swprintf_s(buf, L"GPU N/A");
    }
    SetTextColor(mem, gpu_col);
    RECT r_gpu = {x, 0, x + scale_px(196), h};
    DrawTextW(mem, buf, -1, &r_gpu, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (s.telemetry.fps.active) {
        wchar_t fbuf[24]{};
        swprintf_s(fbuf, L"%.0f FPS", s.telemetry.fps.fps);
        COLORREF fcol = (s.telemetry.fps.fps >= 60.0) ? RGB(74, 222, 128)
                      : (s.telemetry.fps.fps >= 30.0) ? RGB(250, 204, 21)
                      : RGB(248, 113, 113);
        SetTextColor(mem, fcol);
        DrawTextW(mem, fbuf, -1, &r_gpu, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
    x += scale_px(202); // 196 + 6

    // Quick action buttons
    bool gaming_on = (s.mode == OperatingMode::Gaming);
    draw_pill(mem, {x, pill_top, x + scale_px(66), pill_bot},
              gaming_on ? RGB(234, 88, 12) : RGB(38, 46, 60),
              gaming_on ? RGB(255, 255, 255) : RGB(71, 85, 105),
              L"Gaming",
              gaming_on ? RGB(255, 255, 255) : RGB(253, 186, 116),
              font, pill_rad, 1, BTN_GAME);
    x += scale_px(72); // 66 + 6

    bool ai_on = (s.mode == OperatingMode::AiCoding);
    draw_pill(mem, {x, pill_top, x + scale_px(44), pill_bot},
              ai_on ? RGB(147, 51, 234) : RGB(38, 46, 60),
              ai_on ? RGB(255, 255, 255) : RGB(71, 85, 105),
              L"AI",
              ai_on ? RGB(255, 255, 255) : RGB(216, 180, 254),
              font, pill_rad, 2, BTN_AI);
    x += scale_px(50); // 44 + 6

    bool trim_flashing = (win::now_epoch_ms() < trim_flash_until_ms_);
    draw_pill(mem, {x, pill_top, x + scale_px(52), pill_bot},
              trim_flashing ? RGB(22, 163, 74) : RGB(38, 46, 60),
              trim_flashing ? RGB(134, 239, 172) : RGB(71, 85, 105),
              trim_flashing ? L"OK \u2713" : L"Trim",
              trim_flashing ? RGB(255, 255, 255) : RGB(134, 239, 172),
              font, pill_rad, 3, BTN_TRIM);
    x += scale_px(58); // 52 + 6

    draw_pill(mem, {x, pill_top, x + scale_px(58), pill_bot},
              s.bg_paused ? RGB(180, 83, 9) : RGB(38, 46, 60),
              s.bg_paused ? RGB(251, 191, 36) : RGB(71, 85, 105),
              s.bg_paused ? L"Bg:ON" : L"Bg",
              s.bg_paused ? RGB(255, 255, 255) : RGB(226, 232, 240),
              font, pill_rad, 4, BTN_BG);
    x += scale_px(66); // 58 + 8

    // Pending badge (width 44)
    wchar_t pbuf[32]{};
    swprintf_s(pbuf, L"%zu!", s.pending_count);
    COLORREF pbg = s.pending_count > 0 ? RGB(161, 98, 7) : RGB(30, 36, 46);
    COLORREF pfg = s.pending_count > 0 ? RGB(254, 240, 138) : RGB(148, 163, 184);
    draw_pill(mem, {x, pill_top, x + scale_px(44), pill_bot}, pbg, RGB(71, 85, 105), pbuf, pfg, font, pill_rad, 5, BTN_PENDING);
    x += scale_px(50); // 44 + 6

    // Open UI button (rest of width, ~80px at 96 DPI)
    int ui_right = (std::max)(x + scale_px(24), w - scale_px(8));
    draw_pill(mem, {x, pill_top, ui_right, pill_bot}, RGB(30, 64, 175), RGB(96, 165, 250), L"UI", RGB(248, 250, 252), font, pill_rad, 6, BTN_UI);
}

void TrayAndHud::paint_hud_vertical(void* mem_dc, int w, int h, const HudState& s, void* font_p, void* small_font_p) {
    (void)h;
    HDC mem = static_cast<HDC>(mem_dc);
    HFONT font = static_cast<HFONT>(font_p);
    HFONT small_font = static_cast<HFONT>(small_font_p);

    int pad = scale_px(6);
    int gap = scale_px(4);
    int pill_rad = scale_px(6);
    int left = pad;
    int right = w - pad;
    int full_w = right - left;
    int half_w = (full_w - gap) / 2;
    int x1_end = left + half_w;
    int x2 = x1_end + gap;

    COLORREF card_bg = RGB(25, 31, 41);
    COLORREF card_border = RGB(42, 51, 66);
    COLORREF muted_fg = RGB(148, 163, 184);
    wchar_t buf[64]{};

    int y = scale_px(10);

    // Mode pill (full width)
    COLORREF mode_bg = 0;
    COLORREF mode_border = 0;
    const wchar_t* mode_txt = L"AUTO";
    resolve_mode_style(s, mode_bg, mode_border, mode_txt);
    draw_pill(mem, {left, y, right, y + scale_px(32)}, mode_bg, mode_border, mode_txt, RGB(248, 250, 252), font, pill_rad, 0, BTN_MODE);
    y += scale_px(46); // 32 + 14

    // CPU block
    int blk_h = scale_px(50);
    draw_card_box(mem, {left, y, right, y + blk_h}, card_bg, card_border, pill_rad);
    RECT r_lbl = {left + scale_px(2), y + scale_px(4), right - scale_px(2), y + scale_px(22)};
    RECT r_val = {left + scale_px(2), y + scale_px(24), right - scale_px(2), y + blk_h - scale_px(4)};
    HGDIOBJ old_f = SelectObject(mem, small_font);
    SetTextColor(mem, muted_fg);
    DrawTextW(mem, L"CPU", -1, &r_lbl, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem, font);
    if (s.telemetry.cpu_temp_available) {
        swprintf_s(buf, L"%.0f%% %.0f\u00B0C", s.telemetry.cpu_pct, s.telemetry.cpu_temp_c);
        SetTextColor(mem, cpu_temp_rgb(s.telemetry.cpu_temp_c));
    } else {
        swprintf_s(buf, L"%.0f%%", s.telemetry.cpu_pct);
        SetTextColor(mem, RGB(226, 232, 240));
    }
    DrawTextW(mem, buf, -1, &r_val, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem, old_f);
    y += blk_h + scale_px(10);

    // RAM block
    draw_card_box(mem, {left, y, right, y + blk_h}, card_bg, card_border, pill_rad);
    COLORREF rcol = ram_rgb(s);
    r_lbl = {left + scale_px(2), y + scale_px(4), right - scale_px(2), y + scale_px(22)};
    r_val = {left + scale_px(2), y + scale_px(24), right - scale_px(2), y + blk_h - scale_px(4)};
    old_f = SelectObject(mem, small_font);
    swprintf_s(buf, L"RAM %.0f%%", compute_ram_pct(s.telemetry));
    SetTextColor(mem, rcol);
    DrawTextW(mem, buf, -1, &r_lbl, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem, font);
    swprintf_s(buf, L"%.1f/%.1fG", s.telemetry.ram_used_gb, s.telemetry.ram_total_gb);
    DrawTextW(mem, buf, -1, &r_val, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(mem, old_f);
    y += blk_h + scale_px(10);

    // GPU block
    draw_card_box(mem, {left, y, right, y + blk_h}, card_bg, card_border, pill_rad);
    r_lbl = {left + scale_px(2), y + scale_px(4), right - scale_px(2), y + scale_px(22)};
    r_val = {left + scale_px(2), y + scale_px(24), right - scale_px(2), y + blk_h - scale_px(4)};
    old_f = SelectObject(mem, small_font);
    if (s.telemetry.nvml_available) {
        COLORREF gpu_col = (s.telemetry.rtx_temp_c >= s.thermal_warn_c) ? RGB(248, 113, 113) : RGB(196, 181, 253);
        SetTextColor(mem, gpu_col);
        swprintf_s(buf, L"GPU %.0f\u00B0C", s.telemetry.rtx_temp_c);
        DrawTextW(mem, buf, -1, &r_lbl, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(mem, font);
        swprintf_s(buf, L"%.1f/%.1fG", s.telemetry.rtx_vram_used_mb / 1024.0, s.telemetry.rtx_vram_total_mb / 1024.0);
        DrawTextW(mem, buf, -1, &r_val, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        SetTextColor(mem, muted_fg);
        DrawTextW(mem, L"GPU", -1, &r_lbl, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(mem, font);
        DrawTextW(mem, L"N/A", -1, &r_val, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(mem, old_f);
    y += blk_h + scale_px(12);

    // Separator line
    int sep_y = y + scale_px(4);
    HPEN sep_pen = CreatePen(PS_SOLID, 1, RGB(52, 62, 78));
    HGDIOBJ old_pen = SelectObject(mem, sep_pen);
    MoveToEx(mem, left + scale_px(4), sep_y, nullptr);
    LineTo(mem, right - scale_px(4), sep_y);
    SelectObject(mem, old_pen);
    DeleteObject(sep_pen);
    y = sep_y + scale_px(14);

    // Action buttons
    int btn_h = scale_px(36);
    int btn_gap = scale_px(8);

    bool gaming_on = (s.mode == OperatingMode::Gaming);
    draw_pill(mem, {left, y, right, y + btn_h},
              gaming_on ? RGB(234, 88, 12) : RGB(38, 46, 60),
              gaming_on ? RGB(255, 255, 255) : RGB(71, 85, 105),
              L"Gaming",
              gaming_on ? RGB(255, 255, 255) : RGB(253, 186, 116),
              font, pill_rad, 1, BTN_GAME);
    y += btn_h + btn_gap;

    bool ai_on = (s.mode == OperatingMode::AiCoding);
    draw_pill(mem, {left, y, right, y + btn_h},
              ai_on ? RGB(147, 51, 234) : RGB(38, 46, 60),
              ai_on ? RGB(255, 255, 255) : RGB(71, 85, 105),
              L"AI",
              ai_on ? RGB(255, 255, 255) : RGB(216, 180, 254),
              font, pill_rad, 2, BTN_AI);
    y += btn_h + btn_gap;

    // Trim + Bg side-by-side
    bool trim_flashing = (win::now_epoch_ms() < trim_flash_until_ms_);
    draw_pill(mem, {left, y, x1_end, y + btn_h},
              trim_flashing ? RGB(22, 163, 74) : RGB(38, 46, 60),
              trim_flashing ? RGB(134, 239, 172) : RGB(71, 85, 105),
              trim_flashing ? L"OK \u2713" : L"Trim",
              trim_flashing ? RGB(255, 255, 255) : RGB(134, 239, 172),
              small_font, pill_rad, 3, BTN_TRIM);

    draw_pill(mem, {x2, y, right, y + btn_h},
              s.bg_paused ? RGB(180, 83, 9) : RGB(38, 46, 60),
              s.bg_paused ? RGB(251, 191, 36) : RGB(71, 85, 105),
              s.bg_paused ? L"Bg:ON" : L"Bg",
              s.bg_paused ? RGB(255, 255, 255) : RGB(226, 232, 240),
              small_font, pill_rad, 4, BTN_BG);
    y += btn_h + btn_gap;

    // Pending + UI side-by-side
    wchar_t pbuf[32]{};
    swprintf_s(pbuf, L"%zu!", s.pending_count);
    COLORREF pbg = s.pending_count > 0 ? RGB(161, 98, 7) : RGB(30, 36, 46);
    COLORREF pfg = s.pending_count > 0 ? RGB(254, 240, 138) : muted_fg;
    draw_pill(mem, {left, y, x1_end, y + btn_h}, pbg, RGB(71, 85, 105), pbuf, pfg, small_font, pill_rad, 5, BTN_PENDING);

    draw_pill(mem, {x2, y, right, y + btn_h}, RGB(30, 64, 175), RGB(96, 165, 250), L"UI", RGB(248, 250, 252), small_font, pill_rad, 6, BTN_UI);
}

void TrayAndHud::paint_hud() {
    HWND hh = static_cast<HWND>(hud_hwnd_);
    if (!hh) return;
    HudState s;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        s = state_;
    }

    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hh, &ps);
    RECT client{};
    GetClientRect(hh, &client);
    if (client.right <= 0 || client.bottom <= 0) {
        EndPaint(hh, &ps);
        return;
    }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, client.right, client.bottom);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    // Clear button hitboxes before recomputing for current orientation
    for (auto& b : g_hud_buttons) {
        b = {};
    }

    // Background dark slate
    HBRUSH bg = CreateSolidBrush(RGB(18, 22, 29));
    FillRect(mem, &client, bg);
    DeleteObject(bg);

    int outer_rad = scale_px(10);
    HPEN border = CreatePen(PS_SOLID, 1, RGB(52, 62, 78));
    HGDIOBJ old_pen = SelectObject(mem, border);
    HGDIOBJ old_br = SelectObject(mem, GetStockObject(NULL_BRUSH));
    RoundRect(mem, 0, 0, client.right, client.bottom, outer_rad, outer_rad);
    SelectObject(mem, old_br);
    SelectObject(mem, old_pen);
    DeleteObject(border);

    ensure_hud_fonts();
    HFONT font = static_cast<HFONT>(hud_font_);
    HFONT small_font = static_cast<HFONT>(hud_small_font_);
    HFONT old_font = font ? static_cast<HFONT>(SelectObject(mem, font)) : nullptr;
    SetBkMode(mem, TRANSPARENT);

    if (is_vertical_edge(dock_edge_)) {
        paint_hud_vertical(mem, client.right, client.bottom, s, font, small_font);
    } else {
        paint_hud_horizontal(mem, client.right, client.bottom, s, font);
    }

    last_hud_paint_key_ = compute_hud_paint_key(s);
    has_hud_paint_key_ = true;

    if (old_font) SelectObject(mem, old_font);
    BitBlt(hdc, 0, 0, client.right, client.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old_bmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hh, &ps);
}

void TrayAndHud::handle_hud_click(int x, int y) {
    POINT pt{x, y};
    int hit = BTN_NONE;
    for (const auto& b : g_hud_buttons) {
        if (PtInRect(&b.rc, pt)) {
            hit = b.id;
            break;
        }
    }
    switch (hit) {
        case BTN_MODE: {
            OperatingMode cur = OperatingMode::Auto;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                cur = state_.mode;
            }
            if (cb_.on_set_mode) {
                OperatingMode next = (cur == OperatingMode::Auto)
                                         ? OperatingMode::ManualPause
                                         : OperatingMode::Auto;
                cb_.on_set_mode(next);
            }
            break;
        }
        case BTN_GAME: if (cb_.on_start_game_mode) cb_.on_start_game_mode(); break;
        case BTN_AI: if (cb_.on_start_ai_mode) cb_.on_start_ai_mode(); break;
        case BTN_TRIM:
            trim_flash_until_ms_ = win::now_epoch_ms() + 1500;
            if (hud_hwnd_) {
                SetTimer(static_cast<HWND>(hud_hwnd_), kTimerTrimFlash, 1600, nullptr);
                InvalidateRect(static_cast<HWND>(hud_hwnd_), nullptr, FALSE);
            }
            if (cb_.on_trim_ram) cb_.on_trim_ram();
            break;
        case BTN_BG: if (cb_.on_toggle_bg_pause) cb_.on_toggle_bg_pause(); break;
        case BTN_PENDING:
            if (cb_.on_open_approvals) cb_.on_open_approvals();
            else if (cb_.on_open_ui) cb_.on_open_ui();
            break;
        case BTN_UI:
            if (cb_.on_open_ui) cb_.on_open_ui();
            break;
        default: break;
    }
}

void TrayAndHud::apply_dock_geometry(HudDockEdge edge, int preferred_x, int preferred_y, bool notify) {
    HWND hh = static_cast<HWND>(hud_hwnd_);
    if (!hh || in_apply_geom_) return;
    in_apply_geom_ = true;

    bool auto_center = (preferred_x == -1 && preferred_y == -1);
    HMONITOR mon = nullptr;
    if (auto_center) {
        if (hud_hwnd_ && IsWindowVisible(hh)) {
            mon = MonitorFromWindow(hh, MONITOR_DEFAULTTONEAREST);
        } else {
            POINT origin{0, 0};
            mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
        }
    } else {
        POINT pt{preferred_x, preferred_y};
        mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        in_apply_geom_ = false;
        return;
    }

    bool vert = is_vertical_edge(edge);
    int w = scale_px(vert ? kHudVertWidth : kHudHorizWidth);
    int h = scale_px(vert ? kHudVertHeight : kHudHorizHeight);
    int margin = scale_px(6);
    int radius = scale_px(10);

    int min_x = mi.rcWork.left + margin;
    int max_x = (std::max)(min_x, static_cast<int>(mi.rcWork.right) - w - margin);
    int min_y = mi.rcWork.top + margin;
    int max_y = (std::max)(min_y, static_cast<int>(mi.rcWork.bottom) - h - margin);

    int x = min_x;
    int y = min_y;
    int work_w = static_cast<int>(mi.rcWork.right - mi.rcWork.left);
    int work_h = static_cast<int>(mi.rcWork.bottom - mi.rcWork.top);

    switch (edge) {
        case HudDockEdge::Top:
            y = min_y;
            x = auto_center
                    ? std::clamp(static_cast<int>(mi.rcWork.left) + (work_w - w) / 2, min_x, max_x)
                    : std::clamp(preferred_x, min_x, max_x);
            break;
        case HudDockEdge::Bottom:
            y = max_y;
            x = auto_center
                    ? std::clamp(static_cast<int>(mi.rcWork.left) + (work_w - w) / 2, min_x, max_x)
                    : std::clamp(preferred_x, min_x, max_x);
            break;
        case HudDockEdge::Left:
            x = min_x;
            y = auto_center
                    ? std::clamp(static_cast<int>(mi.rcWork.top) + (work_h - h) / 2, min_y, max_y)
                    : std::clamp(preferred_y, min_y, max_y);
            break;
        case HudDockEdge::Right:
            x = max_x;
            y = auto_center
                    ? std::clamp(static_cast<int>(mi.rcWork.top) + (work_h - h) / 2, min_y, max_y)
                    : std::clamp(preferred_y, min_y, max_y);
            break;
        default:
            y = min_y;
            x = min_x;
            break;
    }

    dock_edge_ = edge;
    hud_w_ = w;
    hud_h_ = h;

    SetWindowPos(hh, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, radius, radius);
    if (rgn) {
        if (!SetWindowRgn(hh, rgn, TRUE)) {
            DeleteObject(rgn);
        }
    }
    InvalidateRect(hh, nullptr, FALSE);
    in_apply_geom_ = false;

    if (notify && cb_.on_hud_dock_changed) {
        cb_.on_hud_dock_changed(dock_edge_to_string(edge), x, y);
    }
}

void TrayAndHud::snap_hud_to_edge() {
    HWND hh = static_cast<HWND>(hud_hwnd_);
    if (!hh) return;
    RECT wr{};
    GetWindowRect(hh, &wr);

    // Measure distance from cursor release point so dragging a 960px horizontal bar
    // toward Left/Right edges rotates reliably on every resolution & DPI.
    POINT pt{};
    if (!GetCursorPos(&pt)) {
        pt.x = (wr.left + wr.right) / 2;
        pt.y = (wr.top + wr.bottom) / 2;
    }

    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    int d_top = (std::max)(0, static_cast<int>(pt.y) - static_cast<int>(mi.rcWork.top));
    int d_bottom = (std::max)(0, static_cast<int>(mi.rcWork.bottom) - static_cast<int>(pt.y));
    int d_left = (std::max)(0, static_cast<int>(pt.x) - static_cast<int>(mi.rcWork.left));
    int d_right = (std::max)(0, static_cast<int>(mi.rcWork.right) - static_cast<int>(pt.x));

    HudDockEdge best = HudDockEdge::Top;
    int best_d = d_top;
    if (d_bottom < best_d) { best = HudDockEdge::Bottom; best_d = d_bottom; }
    if (d_left < best_d) { best = HudDockEdge::Left; best_d = d_left; }
    if (d_right < best_d) { best = HudDockEdge::Right; best_d = d_right; }

    bool next_vert = is_vertical_edge(best);
    int next_w = scale_px(next_vert ? kHudVertWidth : kHudHorizWidth);
    int next_h = scale_px(next_vert ? kHudVertHeight : kHudHorizHeight);
    int pref_x = (is_vertical_edge(dock_edge_) != next_vert) ? (pt.x - next_w / 2) : wr.left;
    int pref_y = (is_vertical_edge(dock_edge_) != next_vert) ? (pt.y - next_h / 2) : wr.top;
    apply_dock_geometry(best, pref_x, pref_y, true);
}

void TrayAndHud::handle_perms_dialog_result(bool apply_changes) {
    if (perms_handled_) return;
    perms_handled_ = true;

    bool enable_auto = false;
    bool enable_admin = false;
    bool first_run = perms_first_run_;

    if (apply_changes) {
        if (perms_chk_autostart_) {
            enable_auto = (SendMessageW(static_cast<HWND>(perms_chk_autostart_), BM_GETCHECK, 0, 0) == BST_CHECKED);
        }
        if (perms_chk_admin_) {
            enable_admin = (SendMessageW(static_cast<HWND>(perms_chk_admin_), BM_GETCHECK, 0, 0) == BST_CHECKED);
        }
    }

    HWND pw = static_cast<HWND>(perms_hwnd_);
    perms_hwnd_ = nullptr;
    perms_chk_autostart_ = nullptr;
    perms_chk_admin_ = nullptr;
    if (pw) {
        DestroyWindow(pw);
    }
    destroy_perms_fonts();

    if ((apply_changes || first_run) && cb_.on_permissions_applied) {
        cb_.on_permissions_applied(apply_changes, enable_auto, enable_admin, true);
    }
}

void TrayAndHud::show_permissions_dialog_ui(bool first_run) {
    if (perms_hwnd_ && IsWindow(static_cast<HWND>(perms_hwnd_))) {
        HWND existing = static_cast<HWND>(perms_hwnd_);
        ShowWindow(existing, SW_RESTORE);
        SetForegroundWindow(existing);
        return;
    }

    HINSTANCE hi = static_cast<HINSTANCE>(hinstance_ ? hinstance_ : GetModuleHandleW(nullptr));
    static bool class_registered = false;
    constexpr wchar_t kPermsClass[] = L"ControlLocalPermsDlg";
    if (!class_registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = reinterpret_cast<WNDPROC>(&TrayAndHud::perms_wnd_proc);
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszClassName = kPermsClass;
        RegisterClassW(&wc);
        class_registered = true;
    }

    HudState s;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        s = state_;
    }

    UINT dpi = query_window_dpi(static_cast<HWND>(hud_hwnd_ ? hud_hwnd_ : nullptr));
    auto sx = [dpi](int v) { return MulDiv(v, static_cast<int>(dpi), 96); };

    const int client_w = sx(460);
    const int client_h = sx(260);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    const DWORD ex_style = WS_EX_DLGMODALFRAME;
    RECT wr{0, 0, client_w, client_h};
    AdjustWindowRectEx(&wr, style, FALSE, ex_style);
    int win_w = wr.right - wr.left;
    int win_h = wr.bottom - wr.top;

    POINT origin{0, 0};
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    int pos_x = CW_USEDEFAULT;
    int pos_y = CW_USEDEFAULT;
    if (GetMonitorInfoW(mon, &mi)) {
        pos_x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - win_w) / 2;
        pos_y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - win_h) / 2;
    }

    perms_first_run_ = first_run;
    perms_handled_ = false;
    HWND dlg = CreateWindowExW(
        ex_style, kPermsClass,
        L"Thi\u1EBFt l\u1EADp quy\u1EC1n ch\u1EA1y n\u1EC1n \u2014 Control Local",
        style, pos_x, pos_y, win_w, win_h,
        nullptr, nullptr, hi, nullptr);
    if (!dlg) return;
    perms_hwnd_ = dlg;

    destroy_perms_fonts();
    HFONT title_font = CreateFontW(sx(18), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HFONT body_font = CreateFontW(sx(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    perms_font_title_ = title_font;
    perms_font_body_ = body_font;

    int pad = sx(20);
    int content_w = client_w - pad * 2;

    HWND lbl_title = CreateWindowExW(
        0, L"STATIC",
        L"Thi\u1EBFt l\u1EADp quy\u1EC1n ch\u1EA1y n\u1EC1n \u2014 Control Local",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        pad, sx(16), content_w, sx(28),
        dlg, nullptr, hi, nullptr);
    if (title_font) SendMessageW(lbl_title, WM_SETFONT, reinterpret_cast<WPARAM>(title_font), TRUE);

    HWND lbl_sub = CreateWindowExW(
        0, L"STATIC",
        L"Ch\u1ECDn quy\u1EC1n b\u1EA1n mu\u1ED1n c\u1EA5p (kh\u00F4ng c\u1EA7n g\u00F5 l\u1EC7nh; \u0111\u1ED5i l\u1EA1i b\u1EA5t c\u1EE9 l\u00FAc n\u00E0o trong C\u00E0i \u0111\u1EB7t ho\u1EB7c khay h\u1EC7 th\u1ED1ng):",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        pad, sx(48), content_w, sx(40),
        dlg, nullptr, hi, nullptr);
    if (body_font) SendMessageW(lbl_sub, WM_SETFONT, reinterpret_cast<WPARAM>(body_font), TRUE);

    HWND chk_auto = CreateWindowExW(
        0, L"BUTTON",
        L"T\u1EF1 kh\u1EDFi \u0111\u1ED9ng & ch\u1EA1y n\u1EC1n c\u00F9ng Windows (~8 MB RAM, 0 MB VRAM)",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE,
        pad, sx(98), content_w, sx(36),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(101)), hi, nullptr);
    if (body_font) SendMessageW(chk_auto, WM_SETFONT, reinterpret_cast<WPARAM>(body_font), TRUE);
    bool init_auto = first_run ? true : s.autostart_enabled;
    SendMessageW(chk_auto, BM_SETCHECK, init_auto ? BST_CHECKED : BST_UNCHECKED, 0);
    perms_chk_autostart_ = chk_auto;

    const wchar_t* admin_label = s.elevated_installed
        ? L"\u0110\u00E3 c\u1EA5p quy\u1EC1n Admin 1 l\u1EA7n (ControlLocalElevated \u0111\u00E3 s\u1EB5n s\u00E0ng)"
        : L"C\u1EA5p quy\u1EC1n Admin 1 l\u1EA7n cho Qu\u00E9t s\u00E2u MFT & X\u1EA3 Standby (ch\u1EC9 \u0111\u1ECDc, UAC 1 l\u1EA7n)";
    HWND chk_admin = CreateWindowExW(
        0, L"BUTTON",
        admin_label,
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE,
        pad, sx(140), content_w, sx(42),
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(102)), hi, nullptr);
    if (body_font) SendMessageW(chk_admin, WM_SETFONT, reinterpret_cast<WPARAM>(body_font), TRUE);
    SendMessageW(chk_admin, BM_SETCHECK, s.elevated_installed ? BST_CHECKED : BST_UNCHECKED, 0);
    if (s.elevated_installed) {
        EnableWindow(chk_admin, FALSE);
    }
    perms_chk_admin_ = chk_admin;

    int btn_h = sx(32);
    int btn_y = client_h - pad - btn_h;
    int btn_cancel_w = sx(104);
    int btn_ok_w = sx(154);

    HWND btn_cancel = CreateWindowExW(
        0, L"BUTTON",
        first_run ? L"\u0110\u1EC3 sau" : L"\u0110\u00F3ng",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        client_w - pad - btn_cancel_w, btn_y, btn_cancel_w, btn_h,
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), hi, nullptr);
    if (body_font) SendMessageW(btn_cancel, WM_SETFONT, reinterpret_cast<WPARAM>(body_font), TRUE);

    HWND btn_ok = CreateWindowExW(
        0, L"BUTTON",
        first_run ? L"\u00C1p d\u1EE5ng & B\u1EAFt \u0111\u1EA7u" : L"\u00C1p d\u1EE5ng",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        client_w - pad - btn_cancel_w - sx(10) - btn_ok_w, btn_y, btn_ok_w, btn_h,
        dlg, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDOK)), hi, nullptr);
    if (body_font) SendMessageW(btn_ok, WM_SETFONT, reinterpret_cast<WPARAM>(body_font), TRUE);

    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);
    SetForegroundWindow(dlg);
    SetFocus(btn_ok);
}

long long __stdcall TrayAndHud::perms_wnd_proc(void* hwnd_p, unsigned int msg, unsigned long long wp, long long lp) {
    HWND hwnd = static_cast<HWND>(hwnd_p);
    auto* self = g_instance;
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
            SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
            return reinterpret_cast<long long>(GetSysColorBrush(COLOR_BTNFACE));
        }
        case WM_COMMAND: {
            UINT id = LOWORD(wp);
            if (id == IDOK) {
                self->handle_perms_dialog_result(true);
                return 0;
            }
            if (id == IDCANCEL) {
                self->handle_perms_dialog_result(false);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            self->handle_perms_dialog_result(false);
            return 0;
        case WM_DESTROY:
            if (self->perms_hwnd_ == hwnd_p) {
                self->perms_hwnd_ = nullptr;
                self->perms_chk_autostart_ = nullptr;
                self->perms_chk_admin_ = nullptr;
            }
            self->destroy_perms_fonts();
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

long long __stdcall TrayAndHud::tray_wnd_proc(void* hwnd_p, unsigned int msg, unsigned long long wp, long long lp) {
    HWND hwnd = static_cast<HWND>(hwnd_p);
    auto* self = g_instance;
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_HOTKEY:
            if (wp == kHotkeyToggleHud) {
                self->toggle_hud();
                return 0;
            }
            if (wp == kHotkeyToggleFpsOsd) {
                if (self->cb_.on_toggle_fps_osd) self->cb_.on_toggle_fps_osd();
                return 0;
            }
            if (wp == kHotkeyCycleOsdLayout) {
                if (self->cb_.on_cycle_osd_layout) self->cb_.on_cycle_osd_layout();
                return 0;
            }
            if (wp == kHotkeyToggleOsdDrag) {
                if (self->cb_.on_toggle_osd_drag) self->cb_.on_toggle_osd_drag();
                return 0;
            }
            if (wp == kHotkeyResetFpsStats) {
                if (self->cb_.on_reset_fps_stats) self->cb_.on_reset_fps_stats();
                return 0;
            }
            break;
        case kMsgShowPermsDialog:
            self->show_permissions_dialog_ui(wp != 0);
            return 0;
        case kMsgSetDockEdge:
            self->apply_dock_geometry(static_cast<HudDockEdge>(wp), -1, -1, false);
            return 0;
        case kMsgUpdateUi:
            self->update_tray_icon();
            self->apply_hud_visibility();
            if (self->hud_hwnd_) {
                HWND hh = static_cast<HWND>(self->hud_hwnd_);
                if (IsWindowVisible(hh)) {
                    HudState s;
                    {
                        std::lock_guard<std::mutex> lk(self->mtx_);
                        s = self->state_;
                    }
                    HudPaintKey key = self->compute_hud_paint_key(s);
                    if (!self->has_hud_paint_key_ || !(key == self->last_hud_paint_key_)) {
                        InvalidateRect(hh, nullptr, FALSE);
                    }
                }
            }
            self->apply_fps_overlay_state();
            return 0;
        case kMsgTrayIcon:
            if (lp == WM_RBUTTONUP) {
                self->show_tray_menu();
                return 0;
            }
            if (lp == WM_LBUTTONDBLCLK) {
                if (self->cb_.on_open_ui) self->cb_.on_open_ui();
                return 0;
            }
            break;
        case WM_COMMAND: {
            UINT id = LOWORD(wp);
            if (id == kMenuToggleHud) self->toggle_hud();
            else if (id == kMenuOpenUi && self->cb_.on_open_ui) self->cb_.on_open_ui();
            else if (id == kMenuModeAuto && self->cb_.on_set_mode) self->cb_.on_set_mode(OperatingMode::Auto);
            else if (id == kMenuModeGaming && self->cb_.on_set_mode) self->cb_.on_set_mode(OperatingMode::Gaming);
            else if (id == kMenuModeAi && self->cb_.on_set_mode) self->cb_.on_set_mode(OperatingMode::AiCoding);
            else if (id == kMenuModeEco && self->cb_.on_set_mode) self->cb_.on_set_mode(OperatingMode::Eco);
            else if (id == kMenuModeManual && self->cb_.on_set_mode) self->cb_.on_set_mode(OperatingMode::ManualPause);
            else if (id == kMenuTrimRam && self->cb_.on_trim_ram) self->cb_.on_trim_ram();
            else if (id == kMenuStopAi && self->cb_.on_stop_ai) self->cb_.on_stop_ai();
            else if (id == kMenuToggleBg && self->cb_.on_toggle_bg_pause) self->cb_.on_toggle_bg_pause();
            else if (id == kMenuToggleAutostart && self->cb_.on_toggle_autostart) {
                bool cur = false;
                {
                    std::lock_guard<std::mutex> lk(self->mtx_);
                    cur = self->state_.autostart_enabled;
                }
                self->cb_.on_toggle_autostart(!cur);
            }
            else if (id == kMenuInstallElevated && self->cb_.on_install_elevated_task) {
                self->cb_.on_install_elevated_task();
            }
            else if (id == kMenuOpenPermsDlg) {
                self->open_permissions_dialog();
            }
            else if (id == kMenuUninstall && self->cb_.on_uninstall) {
                self->cb_.on_uninstall();
            }
            else if (id == kMenuOsdOpenSettings && self->cb_.on_open_osd_settings) self->cb_.on_open_osd_settings();
            else if (id == kMenuOsdToggle && self->cb_.on_toggle_fps_osd) self->cb_.on_toggle_fps_osd();
            else if (id == kMenuOsdPreview && self->cb_.on_preview_osd) self->cb_.on_preview_osd();
            else if (id == kMenuOsdUnlockDrag && self->cb_.on_toggle_osd_drag) self->cb_.on_toggle_osd_drag();
            else if (id == kMenuOsdResetStats && self->cb_.on_reset_fps_stats) self->cb_.on_reset_fps_stats();
            else if ((id >= kMenuOsdAutoSwitch && id <= kMenuOsdGraphFps) ||
                     (id >= kMenuOsdMetricGpuBasic && id <= kMenuOsdPresetMsiFull)) {
                OsdConfig cfg;
                {
                    std::lock_guard<std::mutex> lk(self->mtx_);
                    cfg = self->state_.osd;
                }
                if (id == kMenuOsdAutoSwitch) cfg.auto_switch_on_game = !cfg.auto_switch_on_game;
                else if (id == kMenuOsdLayoutCard) cfg.layout = "card";
                else if (id == kMenuOsdLayoutMsi) cfg.layout = "msi";
                else if (id == kMenuOsdLayoutStrip) cfg.layout = "strip";
                else if (id == kMenuOsdLayoutMinimal) cfg.layout = "minimal";
                else if (id == kMenuOsdCornerTL) cfg.corner = "top_left";
                else if (id == kMenuOsdCornerTR) cfg.corner = "top_right";
                else if (id == kMenuOsdCornerBL) cfg.corner = "bottom_left";
                else if (id == kMenuOsdCornerBR) cfg.corner = "bottom_right";
                else if (id == kMenuOsdOp0) cfg.opacity_pct = 0;
                else if (id == kMenuOsdOp45) cfg.opacity_pct = 45;
                else if (id == kMenuOsdOp72) cfg.opacity_pct = 72;
                else if (id == kMenuOsdOp88) cfg.opacity_pct = 88;
                else if (id == kMenuOsdGraphFt) cfg.graph_mode = "frametime";
                else if (id == kMenuOsdGraphFps) cfg.graph_mode = "fps";
                else if (id == kMenuOsdMetricGpuBasic) {
                    bool next = !(cfg.metrics.show_gpu_util && cfg.metrics.show_gpu_temp);
                    cfg.metrics.show_gpu_util = next;
                    cfg.metrics.show_gpu_temp = next;
                } else if (id == kMenuOsdMetricGpuAdv) {
                    bool next = !(cfg.metrics.show_gpu_vram && cfg.metrics.show_gpu_power && cfg.metrics.show_gpu_clock);
                    cfg.metrics.show_gpu_vram = next;
                    cfg.metrics.show_gpu_power = next;
                    cfg.metrics.show_gpu_clock = next;
                } else if (id == kMenuOsdMetricCpu) {
                    bool next = !(cfg.metrics.show_cpu_util && cfg.metrics.show_cpu_temp && cfg.metrics.show_cpu_clock);
                    cfg.metrics.show_cpu_util = next;
                    cfg.metrics.show_cpu_temp = next;
                    cfg.metrics.show_cpu_clock = next;
                } else if (id == kMenuOsdMetricRam) {
                    cfg.metrics.show_ram = !cfg.metrics.show_ram;
                } else if (id == kMenuOsdMetricLow01) {
                    cfg.metrics.show_low_01pct = !cfg.metrics.show_low_01pct;
                } else if (id == kMenuOsdMetricGraph) {
                    cfg.metrics.show_graph = !cfg.metrics.show_graph;
                } else if (id == kMenuOsdPresetFpsOnly) {
                    cfg.layout = "card";
                    cfg.theme = "modern";
                    cfg.opacity_pct = 72;
                    cfg.show_border = true;
                    cfg.metrics = OsdMetricsConfig{};
                } else if (id == kMenuOsdPresetMsiFull) {
                    cfg.layout = "msi";
                    cfg.theme = "msi_classic";
                    cfg.opacity_pct = 80;
                    cfg.show_border = true;
                    auto& m = cfg.metrics;
                    m.show_fps = true;
                    m.show_frametime = true;
                    m.show_avg_fps = true;
                    m.show_low_1pct = true;
                    m.show_low_01pct = true;
                    m.show_graph = true;
                    m.show_api_and_app = true;
                    m.show_gpu_util = true;
                    m.show_gpu_temp = true;
                    m.show_gpu_vram = true;
                    m.show_gpu_power = true;
                    m.show_gpu_clock = true;
                    m.show_cpu_util = true;
                    m.show_cpu_temp = true;
                    m.show_cpu_clock = true;
                    m.show_ram = true;
                }
                if (self->cb_.on_update_osd_config) self->cb_.on_update_osd_config(cfg);
            }
            else if (id == kMenuQuit && self->cb_.on_quit) self->cb_.on_quit();
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

long long __stdcall TrayAndHud::hud_wnd_proc(void* hwnd_p, unsigned int msg, unsigned long long wp, long long lp) {
    HWND hwnd = static_cast<HWND>(hwnd_p);
    auto* self = g_instance;
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_TIMER:
            if (wp == kTimerTrimFlash) {
                KillTimer(hwnd, kTimerTrimFlash);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        case WM_PAINT:
            self->paint_hud();
            return 0;
        case WM_MOUSEMOVE:
            if (!self->hud_hovered_) {
                self->hud_hovered_ = true;
                SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
            }
            if (self->hud_dragging_) {
                POINT pt{};
                GetCursorPos(&pt);
                int dx = pt.x - self->drag_start_x_;
                int dy = pt.y - self->drag_start_y_;
                if (!self->hud_drag_moved_ && (std::abs(dx) > 4 || std::abs(dy) > 4)) {
                    self->hud_drag_moved_ = true;
                }
                if (self->hud_drag_moved_) {
                    int nx = self->drag_win_x_ + dx;
                    int ny = self->drag_win_y_ + dy;
                    SetWindowPos(hwnd, HWND_TOPMOST, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
                }
            }
            return 0;
        case WM_MOUSELEAVE:
            self->hud_hovered_ = false;
            if (!self->hud_dragging_) {
                SetLayeredWindowAttributes(hwnd, 0, 179, LWA_ALPHA);
            }
            return 0;
        case WM_LBUTTONDOWN: {
            int x = static_cast<int>(static_cast<short>(LOWORD(lp)));
            int y = static_cast<int>(static_cast<short>(HIWORD(lp)));
            POINT local{x, y};
            bool on_btn = false;
            for (const auto& b : g_hud_buttons) {
                if (PtInRect(&b.rc, local)) { on_btn = true; break; }
            }
            if (on_btn) {
                self->handle_hud_click(x, y);
            } else {
                POINT pt{};
                GetCursorPos(&pt);
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                self->hud_dragging_ = true;
                self->hud_drag_moved_ = false;
                self->drag_start_x_ = pt.x;
                self->drag_start_y_ = pt.y;
                self->drag_win_x_ = wr.left;
                self->drag_win_y_ = wr.top;
                SetCapture(hwnd);
            }
            return 0;
        }
        case WM_LBUTTONUP:
            if (self->hud_dragging_) {
                bool moved = self->hud_drag_moved_;
                self->hud_dragging_ = false;
                self->hud_drag_moved_ = false;
                ReleaseCapture();
                if (moved) {
                    self->snap_hud_to_edge();
                }
            }
            return 0;
        case WM_CAPTURECHANGED:
            self->hud_dragging_ = false;
            self->hud_drag_moved_ = false;
            return 0;
        case WM_RBUTTONUP:
            self->show_hud_context_menu();
            return 0;
        case WM_DISPLAYCHANGE: {
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            self->apply_dock_geometry(self->dock_edge_, wr.left, wr.top, false);
            return 0;
        }
        case WM_DPICHANGED: {
            if (self->hud_dragging_) return 0;
            int px = 0;
            int py = 0;
            if (lp != 0) {
                const RECT* suggested = reinterpret_cast<const RECT*>(lp);
                px = suggested->left;
                py = suggested->top;
            } else {
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                px = wr.left;
                py = wr.top;
            }
            self->apply_dock_geometry(self->dock_edge_, px, py, false);
            return 0;
        }
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace cl
