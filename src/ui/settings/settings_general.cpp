#include "ui/settings/settings_registry.hpp"

#include <algorithm>

namespace cl::ui {

void render_settings_general(SettingsContext& ctx) {
    const float sc = ctx.sc;
    RulesConfig& draft = ctx.draft;
    const auto& snap = ctx.snap;

    const double ram_total = (snap.telemetry.ram_total_gb > 2.0) ? snap.telemetry.ram_total_gb : 16.0;
    const float ram_min = 2.0f;
    const float ram_max = (std::max)(4.0f, static_cast<float>(ram_total - 0.5));
    const double vram_total = snap.telemetry.rtx_vram_total_mb;

    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("HỆ THỐNG & NGƯỠNG TỰ ĐỘNG");
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Cấu hình ngưỡng RAM, nhiệt độ dGPU và tự dừng Local AI theo phần cứng máy.");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.36f, 0.62f, 1.0f));
    if (ImGui::Button("Tự cân chỉnh theo cấu hình máy")) {
        ctx.state.enqueue("calibrate_rules", nlohmann::json::object(), "calibrate_rules");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.48f, 0.30f, 1.0f));
    if (ImGui::Button("Lưu cài đặt")) {
        ctx.state.enqueue("update_rules", draft, "update_rules");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button("Tải lại")) {
        draft = snap.rules;
    }
    ImGui::SameLine(0.0f, 12.0f * sc);
    if (snap.rules.auto_calibrated) {
        draw_badge("[Đã tự cân chỉnh]", colors::Green);
    } else {
        draw_badge("[Chưa tự cân chỉnh]", colors::Yellow);
    }
    ImGui::Spacing();

    bool any_active = false;

    ImGui::BeginChild("GeneralRamCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Ngưỡng RAM");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("(RAM máy: %.1f GB%s)", ram_total, vram_total > 500.0 ? "" : " | iGPU-only");
    ImGui::Separator();

    ImGui::SetNextItemWidth(320.0f * sc);
    float warn_max = (std::max)(ram_min, ram_max - 0.5f);
    float warn_f = std::clamp(static_cast<float>(draft.ram_warn_gb), ram_min, warn_max);
    if (ImGui::SliderFloat("RAM Cảnh báo (GB)", &warn_f, ram_min, warn_max, "%.1f GB")) {
        draft.ram_warn_gb = warn_f;
        if (draft.ram_critical_gb < draft.ram_warn_gb + 0.5) {
            draft.ram_critical_gb = (std::min)(static_cast<double>(ram_max), draft.ram_warn_gb + 0.5);
        }
    }
    any_active |= ImGui::IsItemActive();

    ImGui::SetNextItemWidth(320.0f * sc);
    float crit_min = (std::min)(ram_max, static_cast<float>(draft.ram_warn_gb + 0.5));
    float crit_f = std::clamp(static_cast<float>(draft.ram_critical_gb), crit_min, ram_max);
    if (ImGui::SliderFloat("RAM Khẩn cấp (GB)", &crit_f, crit_min, ram_max, "%.1f GB")) {
        draft.ram_critical_gb = crit_f;
    }
    any_active |= ImGui::IsItemActive();
    ImGui::EndChild();

    ImGui::Spacing();

    ImGui::BeginChild("GeneralThermalCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Nhiệt độ dGPU & Bảo vệ");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::SetNextItemWidth(280.0f * sc);
    float thermal_f = std::clamp(static_cast<float>(draft.thermal_warn_c), 60.0f, 95.0f);
    if (ImGui::SliderFloat("Cảnh báo nhiệt dGPU (°C)", &thermal_f, 60.0f, 95.0f, "%.0f °C")) {
        draft.thermal_warn_c = thermal_f;
    }
    any_active |= ImGui::IsItemActive();
    ImGui::Checkbox("Tự tắt Local AI khi quá nhiệt dGPU kéo dài", &draft.thermal_auto_stop_ai);
    ImGui::EndChild();

    ImGui::Spacing();

    ImGui::BeginChild("GeneralAiIdleCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Local AI & Pin");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::SetNextItemWidth(280.0f * sc);
    float idle_f = std::clamp(static_cast<float>(draft.ai_auto_idle_mins), 5.0f, 60.0f);
    if (ImGui::SliderFloat("Tự tắt AI khi rảnh (phút)", &idle_f, 5.0f, 60.0f, "%.0f phút")) {
        draft.ai_auto_idle_mins = idle_f;
    }
    any_active |= ImGui::IsItemActive();
    ImGui::Checkbox("Tự tắt Local AI khi rút sạc (chạy pin)", &draft.ai_stop_on_battery);
    ImGui::EndChild();

    ctx.slider_active = any_active;
}

} // namespace cl::ui
