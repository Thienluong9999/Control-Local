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
#include <string>

namespace cl {

namespace {

constexpr UINT kMsgTrayIcon = WM_APP + 1;
constexpr UINT kMsgUpdateUi = WM_APP + 2;
constexpr int kHotkeyToggleHud = 1001;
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
constexpr UINT kMenuQuit = 2099;

constexpr int kHudWidth = 900;
constexpr int kHudHeight = 34;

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

void draw_pill(HDC hdc, RECT rc, COLORREF bg, COLORREF border, const wchar_t* text, COLORREF fg, HFONT font, int btn_slot = -1, int btn_id = BTN_NONE) {
    HBRUSH br = CreateSolidBrush(bg);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ old_br = SelectObject(hdc, br);
    HGDIOBJ old_pen = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, 6, 6);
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

} // namespace

TrayAndHud::~TrayAndHud() {
    if (tray_hwnd_) {
        HWND hw = static_cast<HWND>(tray_hwnd_);
        UnregisterHotKey(hw, kHotkeyToggleHud);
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

bool TrayAndHud::init(void* hinstance, TrayCallbacks callbacks) {
    hinstance_ = hinstance ? hinstance : GetModuleHandleW(nullptr);
    cb_ = std::move(callbacks);
    g_instance = this;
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

    // Mini Hardware Bar (pure Win32 layered topmost tool window, 0 RTX VRAM)
    WNDCLASSW hc{};
    hc.lpfnWndProc = reinterpret_cast<WNDPROC>(&TrayAndHud::hud_wnd_proc);
    hc.hInstance = hi;
    hc.lpszClassName = L"ControlLocalHudBar";
    hc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&hc);

    int screen_w = GetSystemMetrics(SM_CXSCREEN);
    int x = std::max(0, (screen_w - kHudWidth) / 2);
    int y = 6;
    HWND hh = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        hc.lpszClassName,
        L"Control Local Bar",
        WS_POPUP,
        x, y, kHudWidth, kHudHeight,
        nullptr, nullptr, hi, nullptr);
    if (!hh) return false;
    hud_hwnd_ = hh;

    // 70% alpha when idle
    SetLayeredWindowAttributes(hh, 0, 179, LWA_ALPHA);
    HRGN rgn = CreateRoundRectRgn(0, 0, kHudWidth + 1, kHudHeight + 1, 10, 10);
    SetWindowRgn(hh, rgn, TRUE);
    ShowWindow(hh, SW_SHOWNOACTIVATE);
    paint_hud();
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

int TrayAndHud::run_message_loop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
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
    bool hide_fs = s.auto_hide_fullscreen && s.telemetry.is_exclusive_fullscreen;
    HWND hh = static_cast<HWND>(hud_hwnd_);
    if (wants && !hide_fs) {
        if (!IsWindowVisible(hh)) ShowWindow(hh, SW_SHOWNOACTIVATE);
    } else {
        if (IsWindowVisible(hh)) {
            ShowWindow(hh, SW_HIDE);
            EmptyWorkingSet(GetCurrentProcess());
        }
    }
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
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::Auto ? MF_CHECKED : 0), kMenuModeAuto, L"Ch\u1EBF \u0111\u1ED9: Auto");
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::Gaming ? MF_CHECKED : 0), kMenuModeGaming, L"Ch\u1EBF \u0111\u1ED9: Gaming");
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::AiCoding ? MF_CHECKED : 0), kMenuModeAi, L"Ch\u1EBF \u0111\u1ED9: AI Work");
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::Eco ? MF_CHECKED : 0), kMenuModeEco, L"Ch\u1EBF \u0111\u1ED9: Eco");
    AppendMenuW(menu, MF_STRING | (s.mode == OperatingMode::ManualPause ? MF_CHECKED : 0), kMenuModeManual, L"Ch\u1EBF \u0111\u1ED9: Manual");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuTrimRam, L"D\u1ECDn RAM ngay");
    AppendMenuW(menu, MF_STRING, kMenuStopAi, L"T\u1EAFt nhanh Local AI");
    AppendMenuW(menu, MF_STRING, kMenuToggleBg, s.bg_paused ? L"Kh\u00F4i ph\u1EE5c App ch\u1EA1y n\u1EC1n" : L"T\u1EA1m d\u1EEBng App ch\u1EA1y n\u1EC1n");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Tho\u00E1t");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(th);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, th, nullptr);
    PostMessageW(th, WM_NULL, 0, 0);
    DestroyMenu(menu);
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

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, client.right, client.bottom);
    HGDIOBJ old_bmp = SelectObject(mem, bmp);

    // Background dark slate
    HBRUSH bg = CreateSolidBrush(RGB(18, 22, 29));
    FillRect(mem, &client, bg);
    DeleteObject(bg);

    HPEN border = CreatePen(PS_SOLID, 1, RGB(52, 62, 78));
    HGDIOBJ old_pen = SelectObject(mem, border);
    HGDIOBJ old_br = SelectObject(mem, GetStockObject(NULL_BRUSH));
    RoundRect(mem, 0, 0, client.right, client.bottom, 10, 10);
    SelectObject(mem, old_br);
    SelectObject(mem, old_pen);
    DeleteObject(border);

    HFONT font = CreateFontW(13, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HFONT old_font = static_cast<HFONT>(SelectObject(mem, font));
    SetBkMode(mem, TRANSPARENT);

    int x = 8;
    // Mode pill (leftmost, unified color & label)
    COLORREF mode_bg = RGB(22, 163, 74);
    COLORREF mode_border = RGB(134, 239, 172);
    const wchar_t* mode_txt = L"AUTO";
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
    draw_pill(mem, {x, 5, x + 78, kHudHeight - 5}, mode_bg, mode_border, mode_txt, RGB(248, 250, 252), font, 0, BTN_MODE);
    x += 86;

    // CPU metric
    wchar_t buf[128]{};
    swprintf_s(buf, L"CPU %2.0f%%", s.telemetry.cpu_pct);
    SetTextColor(mem, RGB(226, 232, 240));
    RECT r_cpu = {x, 0, x + 68, kHudHeight};
    DrawTextW(mem, buf, -1, &r_cpu, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    x += 74;

    // RAM metric driven dynamically by calibrated RulesConfig
    COLORREF ram_col = (s.telemetry.ram_used_gb < s.ram_warn_gb) ? RGB(74, 222, 128)
                     : (s.telemetry.ram_used_gb < s.ram_critical_gb) ? RGB(250, 204, 21)
                     : RGB(248, 113, 113);
    if (s.ram_is_flex_dual && s.ram_dual_channel_limit_gb > 1.0) {
        const wchar_t* ch_tag = (s.telemetry.ram_used_gb < s.ram_dual_channel_limit_gb) ? L"Dual" : L"Single";
        swprintf_s(buf, L"RAM %.1f/%.1fG (%s)", s.telemetry.ram_used_gb, s.telemetry.ram_total_gb, ch_tag);
    } else {
        double pct = s.telemetry.ram_used_pct;
        if (pct <= 0.0 && s.telemetry.ram_total_gb > 0.0) {
            pct = (s.telemetry.ram_used_gb / s.telemetry.ram_total_gb) * 100.0;
        }
        swprintf_s(buf, L"RAM %.1f/%.1fG (%.0f%%)", s.telemetry.ram_used_gb, s.telemetry.ram_total_gb, pct);
    }
    SetTextColor(mem, ram_col);
    RECT r_ram = {x, 0, x + 162, kHudHeight};
    DrawTextW(mem, buf, -1, &r_ram, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    x += 168;

    // GPU metric (dynamic thermal threshold, vendor-neutral label)
    COLORREF gpu_col = (s.telemetry.rtx_temp_c >= s.thermal_warn_c) ? RGB(248, 113, 113) : RGB(196, 181, 253);
    if (s.telemetry.nvml_available) {
        swprintf_s(buf, L"GPU %.0fC %.1f/%.1fG %.0fW",
                   s.telemetry.rtx_temp_c,
                   s.telemetry.rtx_vram_used_mb / 1024.0,
                   s.telemetry.rtx_vram_total_mb / 1024.0,
                   s.telemetry.rtx_power_w);
    } else {
        swprintf_s(buf, L"GPU N/A");
    }
    SetTextColor(mem, gpu_col);
    RECT r_gpu = {x, 0, x + 196, kHudHeight};
    DrawTextW(mem, buf, -1, &r_gpu, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    x += 202;

    // 1-click quick action buttons with active mode highlights
    bool gaming_on = (s.mode == OperatingMode::Gaming);
    draw_pill(mem, {x, 5, x + 66, kHudHeight - 5},
              gaming_on ? RGB(234, 88, 12) : RGB(38, 46, 60),
              gaming_on ? RGB(255, 255, 255) : RGB(71, 85, 105),
              L"Gaming",
              gaming_on ? RGB(255, 255, 255) : RGB(253, 186, 116),
              font, 1, BTN_GAME);
    x += 72;

    bool ai_on = (s.mode == OperatingMode::AiCoding);
    draw_pill(mem, {x, 5, x + 44, kHudHeight - 5},
              ai_on ? RGB(147, 51, 234) : RGB(38, 46, 60),
              ai_on ? RGB(255, 255, 255) : RGB(71, 85, 105),
              L"AI",
              ai_on ? RGB(255, 255, 255) : RGB(216, 180, 254),
              font, 2, BTN_AI);
    x += 50;

    bool trim_flashing = (win::now_epoch_ms() < trim_flash_until_ms_);
    draw_pill(mem, {x, 5, x + 52, kHudHeight - 5},
              trim_flashing ? RGB(22, 163, 74) : RGB(38, 46, 60),
              trim_flashing ? RGB(134, 239, 172) : RGB(71, 85, 105),
              trim_flashing ? L"OK \u2713" : L"Trim",
              trim_flashing ? RGB(255, 255, 255) : RGB(134, 239, 172),
              font, 3, BTN_TRIM);
    x += 58;

    draw_pill(mem, {x, 5, x + 58, kHudHeight - 5},
              s.bg_paused ? RGB(180, 83, 9) : RGB(38, 46, 60),
              s.bg_paused ? RGB(251, 191, 36) : RGB(71, 85, 105),
              s.bg_paused ? L"Bg:ON" : L"Bg",
              s.bg_paused ? RGB(255, 255, 255) : RGB(226, 232, 240),
              font, 4, BTN_BG);
    x += 66;

    // Pending badge
    wchar_t pbuf[32]{};
    swprintf_s(pbuf, L"%zu!", s.pending_count);
    COLORREF pbg = s.pending_count > 0 ? RGB(161, 98, 7) : RGB(30, 36, 46);
    COLORREF pfg = s.pending_count > 0 ? RGB(254, 240, 138) : RGB(148, 163, 184);
    draw_pill(mem, {x, 5, x + 44, kHudHeight - 5}, pbg, RGB(71, 85, 105), pbuf, pfg, font, 5, BTN_PENDING);
    x += 50;

    // Open UI button
    draw_pill(mem, {x, 5, client.right - 8, kHudHeight - 5}, RGB(30, 64, 175), RGB(96, 165, 250), L"UI", RGB(248, 250, 252), font, 6, BTN_UI);

    SelectObject(mem, old_font);
    DeleteObject(font);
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

void TrayAndHud::snap_hud_to_edge() {
    HWND hh = static_cast<HWND>(hud_hwnd_);
    if (!hh) return;
    RECT wr{};
    GetWindowRect(hh, &wr);
    HMONITOR mon = MonitorFromWindow(hh, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;
    int mid_y = (mi.rcWork.top + mi.rcWork.bottom) / 2;
    int y = (wr.top < mid_y) ? (mi.rcWork.top + 6) : (mi.rcWork.bottom - kHudHeight - 6);
    int x = std::clamp<int>(wr.left, mi.rcWork.left + 6, mi.rcWork.right - kHudWidth - 6);
    SetWindowPos(hh, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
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
            break;
        case kMsgUpdateUi:
            self->update_tray_icon();
            self->apply_hud_visibility();
            if (self->hud_hwnd_) {
                InvalidateRect(static_cast<HWND>(self->hud_hwnd_), nullptr, FALSE);
            }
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
                int nx = self->drag_win_x_ + (pt.x - self->drag_start_x_);
                int ny = self->drag_win_y_ + (pt.y - self->drag_start_y_);
                SetWindowPos(hwnd, HWND_TOPMOST, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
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
                self->hud_dragging_ = false;
                ReleaseCapture();
                self->snap_hud_to_edge();
            }
            return 0;
        default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace cl
