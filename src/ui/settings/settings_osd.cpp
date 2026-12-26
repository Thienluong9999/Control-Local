#include "ui/settings/settings_registry.hpp"

#include <algorithm>
#include <cstdio>

namespace cl::ui {

namespace {

int find_key_index(const std::string& val, const char* const* keys, int count, int fallback = 0) {
    for (int i = 0; i < count; ++i) {
        if (val == keys[i]) return i;
    }
    return fallback;
}

void apply_preset_fps_only(OsdConfig& osd) {
    osd.layout = "card";
    osd.theme = "modern";
    osd.opacity_pct = 72;
    osd.show_border = true;
    osd.graph_height_px = 34;
    osd.metrics = OsdMetricsConfig{};
}

void apply_preset_gaming_temps(OsdConfig& osd) {
    osd.layout = "msi";
    osd.theme = "modern";
    osd.opacity_pct = 76;
    osd.show_border = true;
    osd.graph_height_px = 34;
    auto& m = osd.metrics;
    m = OsdMetricsConfig{};
    m.show_low_01pct = true;
    m.show_gpu_util = true;
    m.show_gpu_temp = true;
    m.show_cpu_util = true;
    m.show_cpu_temp = true;
}

void apply_preset_msi_full(OsdConfig& osd) {
    osd.layout = "msi";
    osd.theme = "msi_classic";
    osd.opacity_pct = 80;
    osd.show_border = true;
    osd.graph_height_px = 34;
    auto& m = osd.metrics;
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
    m.show_battery = false;
    m.show_time = false;
}

void apply_preset_minimal(OsdConfig& osd) {
    osd.layout = "minimal";
    osd.theme = "mono";
    osd.opacity_pct = 0;
    osd.show_border = false;
    auto& m = osd.metrics;
    m = OsdMetricsConfig{};
    m.show_fps = true;
    m.show_frametime = true;
    m.show_avg_fps = false;
    m.show_low_1pct = false;
    m.show_low_01pct = false;
    m.show_graph = false;
    m.show_api_and_app = false;
}

} // namespace

void render_settings_osd(SettingsContext& ctx) {
    const float sc = ctx.sc;
    OsdConfig& osd = ctx.draft.osd;
    const auto& snap = ctx.snap;

    static int64_t last_drag_send_ms = 0;
    bool changed = false;
    bool any_active = false;

    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("GAMING OSD (KIỂU MSI AFTERBURNER)");
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Vẽ trực tiếp bằng DIB 32-bit (0 MiB RTX VRAM, 100%% an toàn Anti-Cheat).");
    ImGui::Separator();
    ImGui::Spacing();

    // Header controls & 1-click presets
    ImGui::BeginChild("OsdHeaderCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    if (ImGui::Checkbox("Bật Gaming OSD", &osd.enabled)) changed = true;
    ImGui::SameLine(0.0f, 16.0f * sc);
    ImGui::PushStyleColor(ImGuiCol_Button,
                          snap.fps_osd_preview ? ImVec4(0.58f, 0.34f, 0.10f, 1.0f) : ImVec4(0.16f, 0.38f, 0.62f, 1.0f));
    if (ImGui::SmallButton(snap.fps_osd_preview ? "Tắt xem trước" : "Xem trước trực tiếp (30s)")) {
        ctx.state.enqueue("preview_osd", {{"duration_sec", snap.fps_osd_preview ? 0 : 30}}, "preview_osd");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton(snap.fps_osd_drag_unlocked ? "Khóa kéo" : "Mở khóa kéo")) {
        ctx.state.enqueue("toggle_fps_drag_unlock", {{"unlocked", !snap.fps_osd_drag_unlocked}}, "toggle_fps_drag_unlock");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset Avg")) {
        ctx.state.enqueue("reset_fps_stats", nlohmann::json::object(), "reset_fps_stats");
    }
    if (!snap.elevated_task_installed) {
        ImGui::SameLine(0.0f, 10.0f * sc);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.44f, 0.10f, 1.0f));
        if (ImGui::SmallButton("Cấp quyền ETW 1 lần")) {
            ctx.state.enqueue("install_elevated_task", nlohmann::json::object(), "install_elevated_task");
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", "Cấp quyền 1 lần để đọc FPS qua Windows ETW — an toàn Anti-Cheat, 0 hook/inject.");
        }
    }

    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Preset nhanh:");
    ImGui::SameLine();
    if (ImGui::SmallButton("Mặc định Chỉ FPS")) { apply_preset_fps_only(osd); changed = true; }
    ImGui::SameLine();
    if (ImGui::SmallButton("Gaming + Nhiệt độ CPU/GPU")) { apply_preset_gaming_temps(osd); changed = true; }
    ImGui::SameLine();
    if (ImGui::SmallButton("MSI Đầy đủ")) { apply_preset_msi_full(osd); changed = true; }
    ImGui::SameLine();
    if (ImGui::SmallButton("Tối giản")) { apply_preset_minimal(osd); changed = true; }
    ImGui::EndChild();

    ImGui::Spacing();

    // Card 1: Metric checklist
    ImGui::BeginChild("OsdMetricsCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Chọn chỉ số hiển thị");
    ImGui::PopStyleColor();
    ImGui::Separator();

    if (ImGui::BeginTable("OsdMetricsGrid", 4, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableSetupColumn("FPS");
        ImGui::TableSetupColumn("GPU");
        ImGui::TableSetupColumn("CPU");
        ImGui::TableSetupColumn("Hệ thống");
        ImGui::TableHeadersRow();
        ImGui::TableNextRow();

        auto& m = osd.metrics;
        ImGui::TableSetColumnIndex(0);
        if (ImGui::Checkbox("FPS hiện tại", &m.show_fps)) changed = true;
        if (ImGui::Checkbox("Frametime (ms)", &m.show_frametime)) changed = true;
        if (ImGui::Checkbox("Average FPS", &m.show_avg_fps)) changed = true;
        if (ImGui::Checkbox("1% Low FPS", &m.show_low_1pct)) changed = true;
        if (ImGui::Checkbox("0.1% Low FPS", &m.show_low_01pct)) changed = true;
        if (ImGui::Checkbox("Biểu đồ", &m.show_graph)) changed = true;
        if (ImGui::Checkbox("Tên Game & API", &m.show_api_and_app)) changed = true;

        ImGui::TableSetColumnIndex(1);
        if (ImGui::Checkbox("GPU % hoạt động", &m.show_gpu_util)) changed = true;
        if (ImGui::Checkbox("GPU Nhiệt độ (°C)", &m.show_gpu_temp)) changed = true;
        if (ImGui::Checkbox("GPU VRAM (GB)", &m.show_gpu_vram)) changed = true;
        if (ImGui::Checkbox("GPU Công suất (W)", &m.show_gpu_power)) changed = true;
        if (ImGui::Checkbox("GPU Xung nhịp (MHz)", &m.show_gpu_clock)) changed = true;

        ImGui::TableSetColumnIndex(2);
        if (ImGui::Checkbox("CPU % hoạt động", &m.show_cpu_util)) changed = true;
        if (ImGui::Checkbox("CPU Nhiệt độ (°C)", &m.show_cpu_temp)) changed = true;
        if (ImGui::Checkbox("CPU Xung Turbo (GHz)", &m.show_cpu_clock)) changed = true;

        ImGui::TableSetColumnIndex(3);
        if (ImGui::Checkbox("RAM (GB & %)", &m.show_ram)) changed = true;
        if (ImGui::Checkbox("Pin / Nguồn AC", &m.show_battery)) changed = true;
        if (ImGui::Checkbox("Đồng hồ (HH:MM)", &m.show_time)) changed = true;

        ImGui::EndTable();
    }
    ImGui::EndChild();

    ImGui::Spacing();

    // Card 2: Appearance & layout
    ImGui::BeginChild("OsdAppearanceCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Giao diện & Vị trí OSD");
    ImGui::PopStyleColor();
    ImGui::Separator();

    static const char* kLayoutLabels[] = {"Thẻ kính tối", "Bảng dọc kiểu MSI", "Thanh siêu mảnh", "Trong suốt 0%"};
    static const char* kLayoutKeys[]   = {"card", "msi", "strip", "minimal"};
    int lay_idx = find_key_index(osd.layout, kLayoutKeys, 4, 0);
    ImGui::SetNextItemWidth(168.0f * sc);
    if (ImGui::Combo("Kiểu bố cục", &lay_idx, kLayoutLabels, 4)) {
        osd.layout = kLayoutKeys[lay_idx];
        changed = true;
    }

    ImGui::SameLine(0.0f, 16.0f * sc);
    static const char* kThemeLabels[] = {"Hiện đại", "MSI Classic", "Neon Cyber", "Trắng tối giản"};
    static const char* kThemeKeys[]   = {"modern", "msi_classic", "neon", "mono"};
    int thm_idx = find_key_index(osd.theme, kThemeKeys, 4, 0);
    ImGui::SetNextItemWidth(148.0f * sc);
    if (ImGui::Combo("Bảng màu", &thm_idx, kThemeLabels, 4)) {
        osd.theme = kThemeKeys[thm_idx];
        changed = true;
    }

    ImGui::SameLine(0.0f, 16.0f * sc);
    static const char* kCornerLabels[] = {"Trên - Trái", "Trên - Phải", "Dưới - Trái", "Dưới - Phải", "Tùy chỉnh"};
    static const char* kCornerKeys[]   = {"top_left", "top_right", "bottom_left", "bottom_right", "custom"};
    int cor_idx = find_key_index(osd.corner, kCornerKeys, 5, 0);
    ImGui::SetNextItemWidth(132.0f * sc);
    if (ImGui::Combo("Vị trí", &cor_idx, kCornerLabels, 5)) {
        osd.corner = kCornerKeys[cor_idx];
        changed = true;
    }

    ImGui::Spacing();

    int scale_val = std::clamp(osd.scale_pct, 85, 140);
    ImGui::SetNextItemWidth(180.0f * sc);
    if (ImGui::SliderInt("Cỡ chữ (%)", &scale_val, 85, 140, "%d%%")) {
        osd.scale_pct = scale_val;
        int64_t now_ms = ui_now_ms();
        if (now_ms - last_drag_send_ms >= 150) {
            last_drag_send_ms = now_ms;
            ctx.state.enqueue("update_osd_config", osd, "update_osd_config");
        }
    }
    any_active |= ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;

    ImGui::SameLine(0.0f, 10.0f * sc);
    const int kScalePresets[4] = {85, 100, 120, 140};
    for (int i = 0; i < 4; ++i) {
        if (i > 0) ImGui::SameLine();
        char lbl[16]{};
        std::snprintf(lbl, sizeof(lbl), "%d%%", kScalePresets[i]);
        if (ImGui::SmallButton(lbl)) {
            osd.scale_pct = kScalePresets[i];
            changed = true;
        }
    }

    ImGui::SetNextItemWidth(180.0f * sc);
    int op = std::clamp(osd.opacity_pct, 0, 90);
    if (ImGui::SliderInt("Độ mờ nền (%)", &op, 0, 90, "%d%%")) {
        osd.opacity_pct = op;
        int64_t now_ms = ui_now_ms();
        if (now_ms - last_drag_send_ms >= 150) {
            last_drag_send_ms = now_ms;
            ctx.state.enqueue("update_osd_config", osd, "update_osd_config");
        }
    }
    any_active |= ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;

    ImGui::SameLine(0.0f, 20.0f * sc);
    if (ImGui::Checkbox("Hiện khung viền", &osd.show_border)) changed = true;

    ImGui::Spacing();

    static const char* kGraphLabels[] = {"Frametime (ms)", "FPS"};
    int gr_idx = (osd.graph_mode == "fps") ? 1 : 0;
    ImGui::SetNextItemWidth(148.0f * sc);
    if (ImGui::Combo("Loại biểu đồ", &gr_idx, kGraphLabels, 2)) {
        osd.graph_mode = (gr_idx == 1) ? "fps" : "frametime";
        changed = true;
    }

    ImGui::SameLine(0.0f, 16.0f * sc);
    static const char* kHeightLabels[] = {"Nhỏ (24px)", "Vừa (34px)", "Cao (48px)"};
    static const int kHeightVals[] = {24, 34, 48};
    int h_idx = (osd.graph_height_px <= 29) ? 0 : (osd.graph_height_px >= 42 ? 2 : 1);
    ImGui::SetNextItemWidth(132.0f * sc);
    if (ImGui::Combo("Chiều cao biểu đồ", &h_idx, kHeightLabels, 3)) {
        osd.graph_height_px = kHeightVals[h_idx];
        changed = true;
    }

    ImGui::SameLine(0.0f, 16.0f * sc);
    static const char* kHzLabels[] = {"2 Hz", "4 Hz", "8 Hz"};
    static const int kHzVals[] = {2, 4, 8};
    int hz_idx = (osd.refresh_hz <= 3) ? 0 : (osd.refresh_hz >= 6 ? 2 : 1);
    ImGui::SetNextItemWidth(96.0f * sc);
    if (ImGui::Combo("Làm mới", &hz_idx, kHzLabels, 3)) {
        osd.refresh_hz = kHzVals[hz_idx];
        changed = true;
    }
    ImGui::EndChild();

    ImGui::Spacing();

    // Card 3: Auto-morph transition behavior
    ImGui::BeginChild("OsdMorphCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Tự chuyển đổi (Game <-> Mini Bar cũ)");
    ImGui::PopStyleColor();
    ImGui::Separator();

    if (ImGui::Checkbox("Tự bung khi vào Game & thu gọn về Mini Bar", &osd.auto_switch_on_game)) changed = true;
    if (ImGui::Checkbox("Ẩn Mini Bar cũ khi đang chơi game", &osd.hide_mini_bar_in_game)) changed = true;
    if (ImGui::Checkbox("Tự về Auto khi đóng hẳn game", &osd.auto_reset_gaming_mode_on_exit)) changed = true;

    ImGui::SetNextItemWidth(220.0f * sc);
    int delay = std::clamp(osd.exit_delay_sec, 1, 8);
    if (ImGui::SliderInt("Độ trễ Alt-Tab (giây)", &delay, 1, 8, "%d giây")) {
        osd.exit_delay_sec = delay;
        int64_t now_ms = ui_now_ms();
        if (now_ms - last_drag_send_ms >= 150) {
            last_drag_send_ms = now_ms;
            ctx.state.enqueue("update_osd_config", osd, "update_osd_config");
        }
    }
    any_active |= ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) changed = true;

    ImGui::TextDisabled("Đóng hẳn game sẽ tắt OSD và bật nổi lại Mini Bar cũ trong dưới 1 giây.");
    ImGui::EndChild();

    if (changed) {
        ctx.state.enqueue("update_osd_config", osd, "update_osd_config");
    }
    ctx.slider_active = any_active;
}

} // namespace cl::ui
