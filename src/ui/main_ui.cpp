#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <psapi.h>
#include <tchar.h>

#include <algorithm>
#include <string>

#include <imgui.h>
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_win32.h>

#include "common/app_modes.hpp"
#include "common/win_utils.hpp"
#include "ui/settings/settings_registry.hpp"
#include "ui/ui_state.hpp"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

constexpr wchar_t kMutexName[] = L"Local\\ControlLocalUiSingleton";
constexpr wchar_t kWndClass[]  = L"ControlLocalMainUiWnd";
constexpr wchar_t kWndTitle[]  = L"Control Local — Bảng điều khiển";
constexpr UINT    kMsgUiWake   = WM_APP + 10;
constexpr UINT    kMsgSwitchTab = WM_APP + 11;

int g_pending_tab_req = -1;
int g_pending_subtab_req = -1;
int g_pending_section_idx = -1;

ID3D11Device*           g_pd3dDevice = nullptr;
ID3D11DeviceContext*    g_pd3dDeviceContext = nullptr;
IDXGISwapChain*         g_pSwapChain = nullptr;
ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;
UINT                    g_ResizeWidth = 0;
UINT                    g_ResizeHeight = 0;
int64_t                 g_last_input_ms = 0;

void create_render_target() {
    ID3D11Texture2D* pBackBuffer = nullptr;
    if (SUCCEEDED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer))) && pBackBuffer) {
        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
        pBackBuffer->Release();
    }
}

void cleanup_render_target() {
    if (g_mainRenderTargetView) {
        g_mainRenderTargetView->Release();
        g_mainRenderTargetView = nullptr;
    }
}

// Select integrated GPU (Intel 0x8086), fallback to first non-NVIDIA adapter (!= 0x10DE).
IDXGIAdapter1* select_igpu_adapter(IDXGIFactory1* factory) {
    IDXGIAdapter1* fallback = nullptr;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
                adapter->Release();
                continue;
            }
            if (desc.VendorId == 0x8086) {
                if (fallback) fallback->Release();
                return adapter;
            }
            if (desc.VendorId != 0x10DE && !fallback) {
                fallback = adapter;
                continue;
            }
        }
        adapter->Release();
    }
    return fallback;
}

bool create_device_d3d(HWND hWnd) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) {
        return false;
    }
    IDXGIAdapter1* chosen = select_igpu_adapter(factory);

    D3D_FEATURE_LEVEL featureLevel{};
    const D3D_FEATURE_LEVEL featureLevelArray[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};

    HRESULT hr = E_FAIL;
    if (chosen) {
        hr = D3D11CreateDevice(
            chosen, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
            featureLevelArray, 2, D3D11_SDK_VERSION,
            &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    }
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
            featureLevelArray, 2, D3D11_SDK_VERSION,
            &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    }

    if (SUCCEEDED(hr)) {
        hr = E_FAIL;
        IDXGIFactory2* factory2 = nullptr;
        if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory2))) && factory2) {
            DXGI_SWAP_CHAIN_DESC1 sd1{};
            sd1.Width = 0;
            sd1.Height = 0;
            sd1.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd1.Stereo = FALSE;
            sd1.SampleDesc.Count = 1;
            sd1.SampleDesc.Quality = 0;
            sd1.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd1.BufferCount = 2;
            sd1.Scaling = DXGI_SCALING_STRETCH;
            sd1.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            sd1.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            sd1.Flags = 0;

            IDXGISwapChain1* sc1 = nullptr;
            hr = factory2->CreateSwapChainForHwnd(g_pd3dDevice, hWnd, &sd1, nullptr, nullptr, &sc1);
            if (SUCCEEDED(hr) && sc1) {
                g_pSwapChain = sc1;
            }
            factory2->Release();
        }
        if (FAILED(hr) || !g_pSwapChain) {
            DXGI_SWAP_CHAIN_DESC sd{};
            sd.BufferCount = 2;
            sd.BufferDesc.Width = 0;
            sd.BufferDesc.Height = 0;
            sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.BufferDesc.RefreshRate.Numerator = 60;
            sd.BufferDesc.RefreshRate.Denominator = 1;
            sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.OutputWindow = hWnd;
            sd.SampleDesc.Count = 1;
            sd.SampleDesc.Quality = 0;
            sd.Windowed = TRUE;
            sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            hr = factory->CreateSwapChain(g_pd3dDevice, &sd, &g_pSwapChain);
        }
    }

    if (chosen) chosen->Release();
    factory->Release();

    if (FAILED(hr) || !g_pSwapChain) return false;
    create_render_target();
    return true;
}

void cleanup_device_d3d() {
    cleanup_render_target();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

void trim_ui_memory(bool trim_dxgi) {
    if (trim_dxgi && g_pd3dDevice) {
        IDXGIDevice3* dxgi_dev3 = nullptr;
        if (SUCCEEDED(g_pd3dDevice->QueryInterface(IID_PPV_ARGS(&dxgi_dev3))) && dxgi_dev3) {
            dxgi_dev3->Trim();
            dxgi_dev3->Release();
        }
    }
    EmptyWorkingSet(GetCurrentProcess());
}

LRESULT WINAPI wnd_proc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MOUSEWHEEL:
        case WM_KEYDOWN:
        case WM_CHAR:
        case WM_SIZE:
            g_last_input_ms = cl::ui::ui_now_ms();
            break;
        default: break;
    }

    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
        case kMsgUiWake:
            return 0;
        case kMsgSwitchTab:
            g_pending_tab_req = static_cast<int>(wParam);
            g_pending_subtab_req = static_cast<int>(LOWORD(lParam));
            g_pending_section_idx = static_cast<int>(HIWORD(lParam));
            return 0;
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) return 0;
            g_ResizeWidth = LOWORD(lParam);
            g_ResizeHeight = HIWORD(lParam);
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_CLOSE:
            DestroyWindow(hWnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

void pin_self_to_igpu() {
    wchar_t exe_buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    std::string self_exe = cl::win::wide_to_utf8(std::wstring_view(exe_buf, len));
    if (cl::win::get_user_gpu_pref_raw(self_exe) != 1) {
        cl::win::set_user_gpu_pref_raw(self_exe, 1);
    }
}

int parse_initial_tab(LPWSTR cmd_line, int& out_settings_subtab, std::string& out_section) {
    out_settings_subtab = 0;
    out_section.clear();
    if (!cmd_line) return 0;
    std::string s = cl::win::to_lower_ascii(cl::win::wide_to_utf8(cmd_line));

    size_t sec_pos = s.find("--section=");
    if (sec_pos != std::string::npos) {
        std::string sec = s.substr(sec_pos + 10);
        size_t sec_end = sec.find_first_of(" \t\"");
        if (sec_end != std::string::npos) sec.resize(sec_end);
        out_section = sec;
    }

    size_t pos = s.find("--tab=");
    if (pos == std::string::npos) {
        if (!out_section.empty()) {
            out_settings_subtab = 0;
            return 4;
        }
        return 0;
    }
    std::string val = s.substr(pos + 6);
    size_t end = val.find_first_of(" \t\"");
    if (end != std::string::npos) val.resize(end);
    if (val == "osd" || val == "fps") {
        out_settings_subtab = 0;
        out_section = "osd";
        return 4;
    }
    if (val == "approvals") {
        out_settings_subtab = 1;
        return 4;
    }
    if (val == "settings" || val == "rules" || val == "ml" || val == "4") {
        out_settings_subtab = 0;
        return 4;
    }
    if (val == "storage" || val == "clean" || val == "search" || val == "3") return 3;
    if (val == "hardware" || val == "ai" || val == "2") return 2;
    if (val == "apps" || val == "processes" || val == "proc" || val == "background" || val == "bg" || val == "1") return 1;
    return 0;
}

void apply_slate_theme() {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0.0f;
    st.ChildRounding = 6.0f;
    st.FrameRounding = 5.0f;
    st.PopupRounding = 6.0f;
    st.ScrollbarRounding = 6.0f;
    st.GrabRounding = 4.0f;
    st.WindowPadding = ImVec2(12.0f, 10.0f);
    st.FramePadding = ImVec2(10.0f, 5.0f);
    st.ItemSpacing = ImVec2(8.0f, 6.0f);
    st.WindowBorderSize = 0.0f;
    st.ChildBorderSize = 1.0f;

    ImVec4* c = st.Colors;
    c[ImGuiCol_WindowBg]         = cl::ui::colors::BgDark;
    c[ImGuiCol_ChildBg]          = cl::ui::colors::BgPanel;
    c[ImGuiCol_PopupBg]          = ImVec4(0.11f, 0.14f, 0.20f, 0.98f);
    c[ImGuiCol_Border]           = cl::ui::colors::Border;
    c[ImGuiCol_FrameBg]          = ImVec4(0.16f, 0.20f, 0.28f, 1.00f);
    c[ImGuiCol_FrameBgHovered]   = ImVec4(0.22f, 0.28f, 0.38f, 1.00f);
    c[ImGuiCol_FrameBgActive]    = ImVec4(0.26f, 0.34f, 0.46f, 1.00f);
    c[ImGuiCol_Button]           = ImVec4(0.19f, 0.26f, 0.37f, 1.00f);
    c[ImGuiCol_ButtonHovered]    = ImVec4(0.26f, 0.36f, 0.50f, 1.00f);
    c[ImGuiCol_ButtonActive]     = ImVec4(0.16f, 0.44f, 0.72f, 1.00f);
    c[ImGuiCol_Header]           = ImVec4(0.20f, 0.32f, 0.48f, 0.85f);
    c[ImGuiCol_HeaderHovered]    = ImVec4(0.26f, 0.40f, 0.58f, 0.95f);
    c[ImGuiCol_HeaderActive]     = ImVec4(0.20f, 0.48f, 0.76f, 1.00f);
    c[ImGuiCol_TableHeaderBg]    = ImVec4(0.14f, 0.18f, 0.25f, 1.00f);
    c[ImGuiCol_TableBorderLight] = ImVec4(0.20f, 0.24f, 0.32f, 0.70f);
    c[ImGuiCol_TableBorderStrong]= ImVec4(0.24f, 0.30f, 0.40f, 1.00f);
    c[ImGuiCol_TableRowBgAlt]    = ImVec4(1.0f, 1.0f, 1.0f, 0.025f);
    c[ImGuiCol_Text]             = cl::ui::colors::TextPrimary;
    c[ImGuiCol_TextDisabled]     = cl::ui::colors::TextMuted;
    c[ImGuiCol_CheckMark]        = cl::ui::colors::Cyan;
    c[ImGuiCol_SliderGrab]       = cl::ui::colors::Cyan;
    c[ImGuiCol_SliderGrabActive] = cl::ui::colors::Purple;
    c[ImGuiCol_PlotLines]        = cl::ui::colors::Cyan;
    c[ImGuiCol_PlotHistogram]    = cl::ui::colors::Green;
}

float g_ui_dpi_scale = 1.0f;

float query_ui_dpi_scale(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static GetDpiForWindowFn fn = []() -> GetDpiForWindowFn {
        HMODULE u32 = GetModuleHandleW(L"user32.dll");
        return u32 ? reinterpret_cast<GetDpiForWindowFn>(
                         reinterpret_cast<void*>(GetProcAddress(u32, "GetDpiForWindow")))
                   : nullptr;
    }();
    UINT dpi = (fn && hwnd) ? fn(hwnd) : 0;
    if (dpi == 0) {
        HDC hdc = GetDC(hwnd);
        if (hdc) {
            dpi = static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX));
            ReleaseDC(hwnd, hdc);
        }
    }
    if (dpi == 0) dpi = 96;
    return std::clamp(static_cast<float>(dpi) / 96.0f, 1.0f, 2.25f);
}

void render_header_bar(cl::ui::UiState& state, const cl::ui::UiSnapshotData& snap) {
    const float sc = g_ui_dpi_scale;
    ImGui::BeginChild("HeaderBar", ImVec2(0.0f, 46.0f * sc), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    struct ModeButtonDef {
        cl::OperatingMode mode;
        const char* wire;
        ImVec4 active_bg;
        ImVec4 active_hover;
        ImVec4 active_border;
        float width;
    };
    static const ModeButtonDef kModes[5] = {
        {cl::OperatingMode::Auto,        "auto",         ImVec4(0.14f, 0.56f, 0.34f, 1.0f), ImVec4(0.18f, 0.66f, 0.40f, 1.0f), cl::ui::colors::Green,  64.0f},
        {cl::OperatingMode::Gaming,      "gaming",       ImVec4(0.82f, 0.42f, 0.10f, 1.0f), ImVec4(0.92f, 0.50f, 0.16f, 1.0f), cl::ui::colors::Orange, 76.0f},
        {cl::OperatingMode::AiCoding,    "ai_coding",    ImVec4(0.48f, 0.28f, 0.78f, 1.0f), ImVec4(0.58f, 0.36f, 0.88f, 1.0f), cl::ui::colors::Purple, 78.0f},
        {cl::OperatingMode::Eco,         "eco",          ImVec4(0.12f, 0.52f, 0.68f, 1.0f), ImVec4(0.18f, 0.62f, 0.78f, 1.0f), cl::ui::colors::Cyan,   56.0f},
        {cl::OperatingMode::ManualPause, "manual_pause", ImVec4(0.36f, 0.42f, 0.52f, 1.0f), ImVec4(0.44f, 0.50f, 0.60f, 1.0f), cl::ui::colors::Gray,   74.0f},
    };

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 6.0f));
    for (int i = 0; i < 5; ++i) {
        if (i > 0) ImGui::SameLine();
        const auto& mb = kModes[i];
        bool active = (snap.active_mode == mb.mode);
        ImVec4 bg = active ? mb.active_bg : ImVec4(0.15f, 0.18f, 0.25f, 1.0f);
        ImVec4 hov = active ? mb.active_hover : ImVec4(0.22f, 0.27f, 0.36f, 1.0f);
        ImVec4 txt = active ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : cl::ui::colors::TextMuted;

        ImGui::PushStyleColor(ImGuiCol_Button, bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hov);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, mb.active_bg);
        ImGui::PushStyleColor(ImGuiCol_Text, txt);
        ImGui::PushStyleColor(ImGuiCol_Border, active ? mb.active_border : cl::ui::colors::Border);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, active ? 1.5f : 1.0f);
        if (ImGui::Button(cl::mode_display_name(mb.mode), ImVec2(mb.width * sc, 26.0f * sc))) {
            state.enqueue("set_mode", {{"mode", mb.wire}}, "set_mode");
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(5);
    }
    ImGui::PopStyleVar();

    ImGui::SameLine(0.0f, 14.0f * sc);
    if (ImGui::Button("Trim RAM", ImVec2(88.0f * sc, 26.0f * sc))) {
        state.enqueue_action("memory", "trim_background_apps", "", nlohmann::json::object(), "Header Trim RAM");
    }

    if (cl::is_local_ai_configured(snap.ai_profiles, snap.telemetry)) {
        ImGui::SameLine();
        ImGui::BeginDisabled(!snap.telemetry.ai_managed_running);
        ImGui::PushStyleColor(ImGuiCol_Button,
                              snap.telemetry.ai_managed_running ? ImVec4(0.68f, 0.20f, 0.22f, 1.0f) : ImVec4(0.32f, 0.16f, 0.18f, 1.0f));
        if (ImGui::Button("Stop AI", ImVec2(76.0f * sc, 26.0f * sc))) {
            state.enqueue_action("local_ai", "stop_ai", "", nlohmann::json::object(), "Header Stop AI");
        }
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (!snap.telemetry.ai_managed_running && snap.telemetry.ai_external_running) {
                ImGui::SetTooltip("Chỉ dừng AI do ControlLocal quản lý (không tác động phiên mở ngoài).\nVào mục GPU & Local AI nếu muốn dừng cả AI mở ngoài.");
            } else {
                ImGui::SetTooltip("Chỉ dừng AI do ControlLocal quản lý — không tác động các phiên llama-server/litellm mở ngoài.");
            }
        }
    }

    ImGui::SameLine();
    if (ImGui::Button(snap.hud_visible ? "Ẩn Mini Bar" : "Mini Bar", ImVec2(98.0f * sc, 26.0f * sc))) {
        state.enqueue("toggle_hud", nlohmann::json::object(), "toggle_hud");
    }

    float right_x = ImGui::GetWindowWidth() - 180.0f * sc;
    if (right_x > ImGui::GetCursorPosX() + 12.0f) {
        ImGui::SameLine(right_x);
    } else {
        ImGui::SameLine();
    }
    if (snap.connected) {
        cl::ui::draw_badge(snap.ml_decision.self_shed_active ? "[ONLINE | SELF_SHED]" : "[ONLINE]",
                           snap.ml_decision.self_shed_active ? cl::ui::colors::Orange : cl::ui::colors::Green);
    } else {
        cl::ui::draw_badge("[OFFLINE]", cl::ui::colors::Red);
    }

    ImGui::EndChild();
}

void render_pending_approval_banner(cl::ui::UiState& state,
                                    const cl::ui::UiSnapshotData& snap,
                                    int& active_tab,
                                    int& subtab_settings_req) {
    if (snap.pending_approvals.empty()) return;

    const auto& p = snap.pending_approvals.front();
    int64_t now = cl::ui::ui_now_ms();
    int64_t remain_sec = (p.expires_ms > now) ? (p.expires_ms - now) / 1000 : 0;

    const float sc = g_ui_dpi_scale;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.28f, 0.22f, 0.08f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, cl::ui::colors::Yellow);
    ImGui::BeginChild("ApprovalAlertBanner", ImVec2(0.0f, 44.0f * sc), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    ImGui::AlignTextToFramePadding();
    cl::ui::draw_badge("ĐỀ XUẤT AI:", cl::ui::colors::Yellow);
    ImGui::SameLine();
    std::string target_short = cl::ui::short_basename(p.request.target);
    std::string summary = p.request.controller + "/" + p.request.action +
                          (target_short.empty() ? "" : (" -> " + target_short));
    ImGui::Text("%s  [%llds]", summary.c_str(), static_cast<long long>(remain_sec));

    if (!p.reasoning_short.empty()) {
        ImGui::SameLine();
        std::string reason = p.reasoning_short;
        constexpr size_t kMaxBytes = 60;
        if (reason.size() > kMaxBytes) {
            size_t cut = kMaxBytes - 3;
            while (cut > 0 && (static_cast<unsigned char>(reason[cut]) & 0xC0u) == 0x80u) {
                --cut;
            }
            reason = reason.substr(0, cut) + "...";
        }
        ImGui::TextDisabled("— %s", reason.c_str());
    }

    float btn_block_w = 278.0f * sc;
    float right_x = ImGui::GetWindowWidth() - btn_block_w;
    if (right_x > ImGui::GetCursorPosX() + 10.0f) {
        ImGui::SameLine(right_x);
    } else {
        ImGui::SameLine();
    }

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.50f, 0.30f, 1.0f));
    if (ImGui::SmallButton("Duyệt##BannerApprove")) {
        state.enqueue("approve_proposal", {{"proposal_id", p.proposal_id}}, "approve_proposal");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.60f, 0.20f, 0.20f, 1.0f));
    if (ImGui::SmallButton("Từ chối##BannerReject")) {
        state.enqueue("reject_proposal", {{"proposal_id", p.proposal_id}}, "reject_proposal");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    std::string view_all = "Xem tất cả (" + std::to_string(snap.pending_approvals.size()) + ")";
    if (ImGui::SmallButton(view_all.c_str())) {
        active_tab = 4;
        subtab_settings_req = 1;
    }

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
}

void render_sidebar(int& active_tab, size_t pending_count) {
    const float sc = g_ui_dpi_scale;
    ImGui::BeginChild("Sidebar", ImVec2(205.0f * sc, -30.0f * sc), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_Text, cl::ui::colors::Cyan);
    ImGui::TextUnformatted("  CONTROL LOCAL");
    ImGui::PopStyleColor();
    ImGui::TextDisabled("  v1.5.3 | User-mode");
    ImGui::Separator();
    ImGui::Spacing();

    static const char* kMainLabels[4] = {
        "1. Tổng quan",
        "2. Ứng dụng",
        "3. GPU & Local AI",
        "4. Dọn rác & File"
    };

    for (int i = 0; i < 4; ++i) {
        if (ImGui::Selectable(kMainLabels[i], active_tab == i, 0, ImVec2(0.0f, 36.0f * sc))) {
            active_tab = i;
        }
    }

    // Push Settings & Audit Log item to the bottom of the sidebar
    float target_y = ImGui::GetWindowHeight() - 56.0f * sc;
    if (target_y > ImGui::GetCursorPosY() + 12.0f * sc) {
        ImGui::SetCursorPosY(target_y);
    }
    ImGui::Separator();
    ImGui::Spacing();

    bool settings_selected = (active_tab == 4);
    std::string settings_label = pending_count > 0
        ? ("Cài đặt & Nhật ký [" + std::to_string(pending_count) + "]###SidebarSettings")
        : std::string("Cài đặt & Nhật ký###SidebarSettings");
    bool highlight = (pending_count > 0 && !settings_selected);
    if (highlight) {
        ImGui::PushStyleColor(ImGuiCol_Text, cl::ui::colors::Yellow);
    }
    if (ImGui::Selectable(settings_label.c_str(), settings_selected, 0, ImVec2(0.0f, 34.0f * sc))) {
        active_tab = 4;
    }
    if (highlight) {
        ImGui::PopStyleColor();
    }

    ImGui::EndChild();
}

void render_status_bar(cl::ui::UiState& state, const cl::ui::UiSnapshotData& snap) {
    ImGui::BeginChild("StatusBar", ImVec2(0.0f, 26.0f * g_ui_dpi_scale), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    auto toast = state.get_toast();
    if (!toast.text.empty() && cl::ui::ui_now_ms() < toast.expire_ms) {
        cl::ui::draw_badge(toast.text.c_str(), toast.ok ? cl::ui::colors::Green : cl::ui::colors::Red);
    } else if (!snap.connected) {
        cl::ui::draw_badge("Đang thử kết nối lại \\\\.\\pipe\\ControlLocalIPC ...", cl::ui::colors::Red);
    } else {
        if (snap.telemetry.cpu_temp_available) {
            ImGui::TextDisabled("CPU: %.0f%% %.0f°C | RAM: %.2f / %.2f GB | dGPU: %.0f°C %.0f / %.0f MB | ML: %s (%.2f ms)",
                                snap.telemetry.cpu_pct, snap.telemetry.cpu_temp_c,
                                snap.telemetry.ram_used_gb, snap.telemetry.ram_total_gb,
                                snap.telemetry.rtx_temp_c, snap.telemetry.rtx_vram_used_mb,
                                snap.telemetry.rtx_vram_total_mb,
                                cl::to_string(snap.ml_decision.predicted_class).c_str(),
                                snap.ml_decision.inference_ms);
        } else {
            ImGui::TextDisabled("CPU: %.0f%% | RAM: %.2f / %.2f GB | dGPU: %.0f°C %.0f / %.0f MB | ML: %s (%.2f ms)",
                                snap.telemetry.cpu_pct,
                                snap.telemetry.ram_used_gb, snap.telemetry.ram_total_gb,
                                snap.telemetry.rtx_temp_c, snap.telemetry.rtx_vram_used_mb,
                                snap.telemetry.rtx_vram_total_mb,
                                cl::to_string(snap.ml_decision.predicted_class).c_str(),
                                snap.ml_decision.inference_ms);
        }
    }
    ImGui::EndChild();
}

} // namespace

int cl::run_ui_main(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    pin_self_to_igpu();

    int initial_settings_subtab = 0;
    std::string initial_section;
    int active_tab = parse_initial_tab(lpCmdLine, initial_settings_subtab, initial_section);
    std::string cmd_lower = lpCmdLine ? cl::win::to_lower_ascii(cl::win::wide_to_utf8(lpCmdLine)) : std::string();
    bool has_explicit_nav = (cmd_lower.find("--tab=") != std::string::npos) ||
                            (cmd_lower.find("--section=") != std::string::npos);
    int initial_section_idx = initial_section.empty()
        ? 0
        : cl::ui::find_settings_module_index(initial_section);

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(kWndClass, nullptr);
        if (existing) {
            if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
            if (has_explicit_nav) {
                PostMessageW(existing, kMsgSwitchTab,
                             static_cast<WPARAM>(active_tab),
                             MAKELPARAM(initial_settings_subtab, initial_section_idx));
            }
        }
        CloseHandle(hMutex);
        return 0;
    }

    int subtab_settings_req = -1;
    std::string settings_section_req = initial_section;
    if (active_tab == 4) {
        subtab_settings_req = initial_settings_subtab;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWndClass;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, kWndClass, kWndTitle,
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 780,
        nullptr, nullptr, wc.hInstance, nullptr);

    if (!hwnd) {
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    BOOL dark_mode = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark_mode, sizeof(dark_mode));

    g_ui_dpi_scale = query_ui_dpi_scale(hwnd);
    {
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        int win_w = static_cast<int>(1280.0f * g_ui_dpi_scale);
        int win_h = static_cast<int>(780.0f * g_ui_dpi_scale);
        if (GetMonitorInfoW(mon, &mi)) {
            int max_w = static_cast<int>(mi.rcWork.right - mi.rcWork.left) - 40;
            int max_h = static_cast<int>(mi.rcWork.bottom - mi.rcWork.top) - 40;
            if (max_w > 640) win_w = (std::min)(win_w, max_w);
            if (max_h > 480) win_h = (std::min)(win_h, max_h);
        }
        SetWindowPos(hwnd, nullptr, 0, 0, win_w, win_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        g_ResizeWidth = 0;
        g_ResizeHeight = 0;
    }

    if (!create_device_d3d(hwnd)) {
        cleanup_device_d3d();
        DestroyWindow(hwnd);
        UnregisterClassW(kWndClass, wc.hInstance);
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ImFontGlyphRangesBuilder glyph_builder;
    glyph_builder.AddRanges(io.Fonts->GetGlyphRangesVietnamese());
    glyph_builder.AddText("\xC2\xB0\xE2\x9C\x93\xE2\x80\x94\xE2\x80\xA2\xE2\x80\xA6");
    ImVector<ImWchar> glyph_ranges;
    glyph_builder.BuildRanges(&glyph_ranges);

    ImFontConfig font_cfg{};
    font_cfg.OversampleH = 2;
    font_cfg.OversampleV = 1;
    font_cfg.PixelSnapH = true;

    ImFont* font = io.Fonts->AddFontFromFileTTF(
        "C:\\Windows\\Fonts\\segoeui.ttf", 16.5f * g_ui_dpi_scale, &font_cfg, glyph_ranges.Data);
    if (!font) {
        io.Fonts->AddFontDefault();
    }
    io.Fonts->Build();

    apply_slate_theme();
    if (g_ui_dpi_scale > 1.01f) {
        ImGui::GetStyle().ScaleAllSizes(g_ui_dpi_scale);
    }

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    cl::ui::UiState ui_state;
    ui_state.set_notify_hwnd(hwnd);
    ui_state.start();
    ui_state.wait_first_snapshot(180);

    auto render_frame = [&](const cl::ui::UiSnapshotData& snap) {
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);
        ImGui::Begin("Root", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

        render_header_bar(ui_state, snap);

        if (!snap.connected) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.32f, 0.12f, 0.12f, 1.0f));
            ImGui::BeginChild("OfflineBanner", ImVec2(0.0f, 34.0f * g_ui_dpi_scale), ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar);
            cl::ui::draw_badge("Chưa kết nối được dịch vụ nền ControlLocal.exe. Hãy đảm bảo ControlLocal.exe đang chạy.",
                               ImVec4(1.0f, 0.85f, 0.85f, 1.0f));
            ImGui::EndChild();
            ImGui::PopStyleColor();
        } else {
            render_pending_approval_banner(ui_state, snap, active_tab, subtab_settings_req);
        }

        render_sidebar(active_tab, snap.pending_approvals.size());
        ImGui::SameLine();

        ui_state.set_storage_tab_active(active_tab == 3);
        ImGui::BeginChild("MainContent", ImVec2(0.0f, -30.0f * g_ui_dpi_scale), ImGuiChildFlags_Borders);
        switch (active_tab) {
            case 0: cl::ui::render_panel_monitor(ui_state, snap); break;
            case 1: cl::ui::render_panel_apps(ui_state, snap); break;
            case 2: cl::ui::render_panel_hardware_ai(ui_state, snap); break;
            case 3: cl::ui::render_panel_storage(ui_state, snap); break;
            case 4: cl::ui::render_panel_settings(ui_state, snap, subtab_settings_req, settings_section_req); break;
            default: cl::ui::render_panel_monitor(ui_state, snap); break;
        }
        ImGui::EndChild();

        render_status_bar(ui_state, snap);
        ImGui::End();

        ImGui::Render();
        const float clear_color[4] = {0.08f, 0.10f, 0.14f, 1.0f};
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    };

    // Populate backbuffer before showing the window so Frame 1 never flashes blank or [OFFLINE]
    {
        auto first_snap = ui_state.snapshot();
        render_frame(*first_snap);
        g_pSwapChain->Present(0, 0);
    }

    g_last_input_ms = cl::ui::ui_now_ms();
    ShowWindow(hwnd, nCmdShow ? nCmdShow : SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    bool done = false;
    bool minimized_trimmed = false;
    int64_t unfocused_since_ms = 0;
    bool unfocused_trimmed = false;
    while (!done) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (g_pending_tab_req >= 0) {
            active_tab = g_pending_tab_req;
            subtab_settings_req = g_pending_subtab_req;
            const auto& mods = cl::ui::all_settings_modules();
            if (g_pending_section_idx >= 0 &&
                g_pending_section_idx < static_cast<int>(mods.size())) {
                settings_section_req = mods[g_pending_section_idx].id;
            }
            g_pending_tab_req = -1;
            g_pending_subtab_req = -1;
            g_pending_section_idx = -1;
        }

        if (IsIconic(hwnd)) {
            if (!minimized_trimmed) {
                trim_ui_memory(false);
                minimized_trimmed = true;
            }
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 1000, QS_ALLINPUT);
            continue;
        }
        minimized_trimmed = false;

        if (g_ResizeWidth != 0 && g_ResizeHeight != 0) {
            cleanup_render_target();
            g_pSwapChain->ResizeBuffers(0, g_ResizeWidth, g_ResizeHeight, DXGI_FORMAT_UNKNOWN, 0);
            g_ResizeWidth = g_ResizeHeight = 0;
            create_render_target();
        }

        auto snap_ptr = ui_state.snapshot();
        const auto& snap = *snap_ptr;
        render_frame(snap);
        g_pSwapChain->Present(1, 0);

        int64_t now_ms = cl::ui::ui_now_ms();
        bool focused = (GetForegroundWindow() == hwnd);
        if (focused) {
            unfocused_since_ms = 0;
            unfocused_trimmed = false;
        } else {
            if (unfocused_since_ms == 0) unfocused_since_ms = now_ms;
            if (!unfocused_trimmed && (now_ms - unfocused_since_ms) > 60000) {
                trim_ui_memory(false);
                unfocused_trimmed = true;
            }
        }

        bool interacting = (now_ms - g_last_input_ms) < 1500
                           || snap.storage_status.running
                           || snap.storage_status.ai_busy;
        if (!interacting) {
            DWORD wait_ms = focused ? 250 : 1000;
            MsgWaitForMultipleObjects(0, nullptr, FALSE, wait_ms, QS_ALLINPUT);
        }
    }

    ui_state.stop();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    cleanup_device_d3d();
    DestroyWindow(hwnd);
    UnregisterClassW(kWndClass, wc.hInstance);
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
