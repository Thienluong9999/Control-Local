#include "ui/ui_state.hpp"

#include <string>

namespace cl::ui {

void render_startup_subtab(UiState& state, const UiSnapshotData& snap) {
    ImGui::TextUnformatted("Ứng dụng tự khởi động cùng Windows (HKCU\\...\\Run & StartupApproved)");
    ImGui::SameLine();
    if (ImGui::SmallButton("Làm mới")) {
        state.request_extras_refresh();
    }
    ImGui::Spacing();

    if (snap.startup_apps.empty()) {
        ImGui::TextDisabled("Không tìm thấy ứng dụng khởi động nào trong HKCU\\Run.");
        return;
    }

    if (ImGui::BeginTable("StartupTable", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, -1.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Tên", ImGuiTableColumnFlags_WidthFixed, 220.0f);
        ImGui::TableSetupColumn("Lệnh khởi động", ImGuiTableColumnFlags_WidthStretch, 2.5f);
        ImGui::TableSetupColumn("Trạng thái", ImGuiTableColumnFlags_WidthFixed, 108.0f);
        ImGui::TableSetupColumn("Thao tác", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < snap.startup_apps.size(); ++i) {
            const auto& s = snap.startup_apps[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(s.name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(s.command.c_str());
            if (!s.command.empty() && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", s.command.c_str());
            }
            ImGui::TableSetColumnIndex(2);
            draw_badge(s.enabled ? "Đang bật" : "Đã tắt", s.enabled ? colors::Green : colors::Gray);
            ImGui::TableSetColumnIndex(3);
            if (ImGui::SmallButton(s.enabled ? "Tắt" : "Bật")) {
                state.enqueue_action("bg_apps", "toggle_startup_app", s.name,
                                     {{"name", s.name}, {"enabled", !s.enabled}}, "Toggle startup app");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

} // namespace cl::ui
