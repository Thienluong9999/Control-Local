#include "ui/settings/settings_registry.hpp"

#include <algorithm>
#include <string>

namespace cl::ui {

void render_settings_minibar(SettingsContext& ctx) {
    const float sc = ctx.sc;
    RulesConfig& draft = ctx.draft;
    const auto& snap = ctx.snap;

    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("MINI HARDWARE BAR");
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Thanh theo dõi gọn nổi ở cạnh màn hình (0 MiB dGPU VRAM, tự trả lại khi thoát game).");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginChild("MiniBarDisplayCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Hiển thị & Vị trí ghim cạnh");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::PushStyleColor(ImGuiCol_Button,
                          snap.hud_visible ? ImVec4(0.16f, 0.44f, 0.30f, 1.0f) : ImVec4(0.24f, 0.30f, 0.40f, 1.0f));
    if (ImGui::Button(snap.hud_visible ? "Ẩn Mini Bar (Ctrl+Alt+H)" : "Hiện Mini Bar (Ctrl+Alt+H)")) {
        ctx.state.enqueue("toggle_hud", nlohmann::json::object(), "toggle_hud");
    }
    ImGui::PopStyleColor();
    ImGui::Spacing();

    ImGui::TextUnformatted("Ghim nhanh vào cạnh màn hình:");
    struct EdgeBtn {
        const char* key;
        const char* label;
    };
    static const EdgeBtn kEdges[4] = {
        {"top",    "Trên"},
        {"bottom", "Dưới"},
        {"left",   "Trái (Dọc)"},
        {"right",  "Phải (Dọc)"},
    };
    const std::string cur_edge = snap.rules.hud_dock_edge.empty() ? "top" : snap.rules.hud_dock_edge;
    for (int i = 0; i < 4; ++i) {
        if (i > 0) ImGui::SameLine();
        bool active = (cur_edge == kEdges[i].key);
        ImGui::PushStyleColor(ImGuiCol_Button,
                              active ? ImVec4(0.16f, 0.46f, 0.72f, 1.0f) : ImVec4(0.18f, 0.22f, 0.30f, 1.0f));
        if (ImGui::Button(kEdges[i].label, ImVec2(104.0f * sc, 28.0f * sc))) {
            draft.hud_dock_edge = kEdges[i].key;
            draft.hud_pos_x = -1;
            draft.hud_pos_y = -1;
            ctx.state.enqueue("set_hud_dock", {{"edge", kEdges[i].key}}, "set_hud_dock");
        }
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    if (ImGui::Checkbox("Tự ẩn Mini Hardware Bar khi cửa sổ Fullscreen", &draft.hud_auto_hide_fullscreen)) {
        ctx.state.enqueue("update_rules", draft, "update_rules");
    }
    ImGui::EndChild();

    ImGui::Spacing();

    bool any_active = false;
    ImGui::BeginChild("MiniBarFlexRamCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Chế độ Flex RAM bất đối xứng");
    ImGui::PopStyleColor();
    ImGui::Separator();

    const double ram_total = (snap.telemetry.ram_total_gb > 2.0) ? snap.telemetry.ram_total_gb : 16.0;
    const float dual_max = (std::max)(4.0f, static_cast<float>(ram_total - 0.5));
    ImGui::Checkbox("Hiển thị nhãn Dual-Ch / Single-Ch trên Mini Bar", &draft.ram_is_flex_dual);
    if (draft.ram_is_flex_dual) {
        ImGui::SetNextItemWidth(280.0f * sc);
        float f = std::clamp(static_cast<float>(draft.ram_dual_channel_limit_gb), 0.0f, dual_max);
        if (ImGui::SliderFloat("Ngưỡng Dual-Channel (GB)", &f, 0.0f, dual_max, "%.1f GB")) {
            draft.ram_dual_channel_limit_gb = f;
        }
        any_active |= ImGui::IsItemActive();
    }
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.48f, 0.30f, 1.0f));
    if (ImGui::Button("Lưu cài đặt##MiniBarSave")) {
        ctx.state.enqueue("update_rules", draft, "update_rules");
    }
    ImGui::PopStyleColor();
    ImGui::EndChild();

    ImGui::Spacing();

    ImGui::BeginChild("HotkeysRefCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Phím tắt toàn cục");
    ImGui::PopStyleColor();
    ImGui::Separator();

    if (ImGui::BeginTable("HotkeysTable", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Tổ hợp phím", ImGuiTableColumnFlags_WidthFixed, 175.0f * sc);
        ImGui::TableSetupColumn("Chức năng", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        const char* keys[] = {
            "Ctrl + Alt + H",
            "Ctrl + Alt + F",
            "Ctrl + Alt + G",
            "Ctrl + Alt + Shift + F",
            "Ctrl + Alt + R",
        };
        const char* desc[] = {
            "Hiện / Ẩn Mini Hardware Bar",
            "Bật / Tắt Gaming OSD thủ công (không ẩn nhầm Mini Bar ở Desktop)",
            "Đổi nhanh bố cục OSD (Thẻ kính -> MSI dọc -> Thanh mảnh -> Tối giản)",
            "Mở khóa / Khóa kéo thả vị trí Gaming OSD",
            "Đặt lại thống kê Average / 1% Low / 0.1% Low FPS",
        };
        for (int i = 0; i < 5; ++i) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            draw_badge(keys[i], colors::Yellow);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(desc[i]);
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    ctx.slider_active = any_active;
}

} // namespace cl::ui
