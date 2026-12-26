#include "ui/settings/settings_registry.hpp"

#include <string>

namespace cl::ui {

void render_settings_automation(SettingsContext& ctx) {
    const float sc = ctx.sc;
    const auto& snap = ctx.snap;
    const auto& s = snap.ml_stats;

    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("TỰ ĐỘNG HÓA & TINY-ML");
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Bộ phân loại nhẹ chạy tại chỗ và hồ sơ ứng dụng mà Control Local đã ghi nhận.");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginChild("TinyMlStatusCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Trạng thái mô hình Tiny-ML");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::Text("Phiên bản: v%d  |  Số cây: %zu  |  Mẫu đo: %zu  |  Nhãn duyệt (gold): %zu",
                s.model_version, s.num_trees, s.telemetry_rows, s.gold_label_rows);
    ImGui::Text("Trạng thái: ");
    ImGui::SameLine();
    draw_badge(s.retrain_in_progress ? "[Đang huấn luyện...]" : s.last_retrain_status.c_str(),
               s.retrain_in_progress ? colors::Yellow : colors::Green);
    ImGui::Spacing();
    ImGui::BeginDisabled(s.retrain_in_progress);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.36f, 0.62f, 1.0f));
    if (ImGui::Button("Huấn luyện lại theo thói quen", ImVec2(240.0f * sc, 28.0f * sc))) {
        ctx.state.enqueue("retrain_ml", nlohmann::json::object(), "retrain_ml");
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, 14.0f * sc);
    ImGui::TextDisabled("Dữ liệu telemetry.csv: %.2f MB", s.telemetry_file_mb);
    ImGui::EndChild();

    ImGui::Spacing();

    std::string profiles_hdr = "Hồ sơ ứng dụng đã học (" + std::to_string(snap.app_profiles.size()) + ")";
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted(profiles_hdr.c_str());
    ImGui::PopStyleColor();

    if (ImGui::BeginTable("AppProfilesTable", 9,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, -6.0f * sc))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Ứng dụng", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Ghim", ImGuiTableColumnFlags_WidthFixed, 76.0f * sc);
        ImGui::TableSetupColumn("Loại", ImGuiTableColumnFlags_WidthFixed, 84.0f * sc);
        ImGui::TableSetupColumn("GPU", ImGuiTableColumnFlags_WidthFixed, 72.0f * sc);
        ImGui::TableSetupColumn("Chính sách", ImGuiTableColumnFlags_WidthFixed, 96.0f * sc);
        ImGui::TableSetupColumn("TB/Đỉnh RAM", ImGuiTableColumnFlags_WidthFixed, 108.0f * sc);
        ImGui::TableSetupColumn("Đỉnh VRAM", ImGuiTableColumnFlags_WidthFixed, 80.0f * sc);
        ImGui::TableSetupColumn("Lượt/Phút", ImGuiTableColumnFlags_WidthFixed, 84.0f * sc);
        ImGui::TableSetupColumn("Giờ chạy", ImGuiTableColumnFlags_WidthFixed, 108.0f * sc);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < snap.app_profiles.size(); ++i) {
            const auto& ap = snap.app_profiles[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(short_basename(ap.exe_path).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ap.exe_path.c_str());

            ImGui::TableSetColumnIndex(1);
            if (ImGui::SmallButton(ap.user_pinned ? "Bỏ ghim" : "Ghim")) {
                if (ap.user_pinned) {
                    ctx.state.enqueue("unpin_app", {{"exe_path", ap.exe_path}}, "unpin_app");
                } else {
                    ctx.state.enqueue("pin_app", {
                        {"exe_path", ap.exe_path},
                        {"pinned_gpu_pref", ap.pinned_gpu_pref},
                        {"bg_policy", ap.bg_policy},
                        {"category", ap.category}
                    }, "pin_app");
                }
            }
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(ap.category.c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(gpu_pref_label(ap.pinned_gpu_pref));
            ImGui::TableSetColumnIndex(4);
            ImGui::TextUnformatted(bg_policy_label_vi(ap.bg_policy));
            ImGui::TableSetColumnIndex(5);
            ImGui::Text("%.0f / %.0f MB", ap.avg_ram_mb, ap.peak_ram_mb);
            ImGui::TableSetColumnIndex(6);
            ImGui::Text("%.0f MB", ap.peak_vram_mb);
            ImGui::TableSetColumnIndex(7);
            ImGui::Text("%u / %.0fp", ap.launch_count, ap.total_active_mins);
            ImGui::TableSetColumnIndex(8);
            std::string hrs;
            for (size_t h = 0; h < ap.typical_hours.size(); ++h) {
                if (h > 0) hrs += ",";
                hrs += std::to_string(ap.typical_hours[h]) + "h";
            }
            ImGui::TextUnformatted(hrs.empty() ? "-" : hrs.c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ctx.slider_active = false;
}

} // namespace cl::ui
