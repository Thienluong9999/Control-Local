#include "ui/settings/settings_registry.hpp"

#include <algorithm>

namespace cl::ui {

void render_settings_advanced(SettingsContext& ctx) {
    const float sc = ctx.sc;
    RulesConfig& draft = ctx.draft;
    const auto& snap = ctx.snap;

    const double ram_total = (snap.telemetry.ram_total_gb > 2.0) ? snap.telemetry.ram_total_gb : 16.0;
    const double vram_total = snap.telemetry.rtx_vram_total_mb;

    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("NÂNG CAO (CHUYÊN GIA)");
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Thông số SELF_SHED, ngưỡng đánh thức AI, chu kỳ lấy mẫu và chi tiết bộ nhớ Tiny-ML.");
    ImGui::Separator();
    ImGui::Spacing();

    bool any_active = false;

    ImGui::BeginChild("AdvSelfShedCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("SELF_SHED & Nhiệt độ duy trì");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::SetNextItemWidth(280.0f * sc);
    float shed_ram_max = (std::max)(2.0f, static_cast<float>(ram_total * 0.5));
    float f = std::clamp(static_cast<float>(draft.self_shed_ram_free_gb), 0.5f, shed_ram_max);
    if (ImGui::SliderFloat("SELF_SHED RAM trống (GB)", &f, 0.5f, shed_ram_max, "%.1f GB")) {
        draft.self_shed_ram_free_gb = f;
    }
    any_active |= ImGui::IsItemActive();

    ImGui::SetNextItemWidth(280.0f * sc);
    f = static_cast<float>(draft.self_shed_gpu_util_pct);
    if (ImGui::SliderFloat("SELF_SHED GPU tải (%)", &f, 50.0f, 99.0f, "%.0f%%")) {
        draft.self_shed_gpu_util_pct = f;
    }
    any_active |= ImGui::IsItemActive();

    ImGui::SetNextItemWidth(280.0f * sc);
    ImGui::SliderInt("SELF_SHED GPU duy trì (giây)", &draft.self_shed_gpu_sustain_sec, 1, 30);
    any_active |= ImGui::IsItemActive();

    ImGui::SetNextItemWidth(280.0f * sc);
    ImGui::SliderInt("SELF_SHED trễ phục hồi (giây)", &draft.self_shed_hysteresis_sec, 5, 60);
    any_active |= ImGui::IsItemActive();

    ImGui::SetNextItemWidth(280.0f * sc);
    ImGui::SliderInt("Duy trì quá nhiệt dGPU (giây)", &draft.thermal_sustain_sec, 3, 30);
    any_active |= ImGui::IsItemActive();
    ImGui::EndChild();

    ImGui::Spacing();

    const bool ai_configured = is_local_ai_configured(snap.ai_profiles, snap.telemetry);
    ImGui::BeginChild("AdvTrimAiCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted(ai_configured ? "Dọn RAM nền & Đánh thức Local AI" : "Dọn RAM nền");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::Checkbox("Tự Trim app nền khi RAM Khẩn cấp", &draft.auto_trim_bg_on_ram_critical);

    ImGui::SetNextItemWidth(280.0f * sc);
    f = static_cast<float>(draft.bg_trim_min_mb);
    if (ImGui::SliderFloat("Mức RAM tối thiểu để Trim (MB)", &f, 20.0f, 300.0f, "%.0f MB")) {
        draft.bg_trim_min_mb = f;
    }
    any_active |= ImGui::IsItemActive();

    auto render_wake_controls = [&]() {
        float wake_ram_max = (std::max)(8.0f, static_cast<float>(ram_total * 0.6));
        ImGui::SetNextItemWidth(280.0f * sc);
        f = std::clamp(static_cast<float>(draft.wake_ai_min_ram_free_gb), 1.5f, wake_ram_max);
        if (ImGui::SliderFloat("Bật AI: RAM trống tối thiểu (GB)", &f, 1.5f, wake_ram_max, "%.1f GB")) {
            draft.wake_ai_min_ram_free_gb = f;
        }
        any_active |= ImGui::IsItemActive();

        if (vram_total > 500.0) {
            float vram_max = static_cast<float>(vram_total);
            ImGui::SetNextItemWidth(280.0f * sc);
            f = std::clamp(static_cast<float>(draft.wake_ai_min_vram_free_mb), 500.0f, vram_max);
            if (ImGui::SliderFloat("Bật AI: VRAM trống tối thiểu (MB)", &f, 500.0f, vram_max, "%.0f MB")) {
                draft.wake_ai_min_vram_free_mb = f;
            }
            any_active |= ImGui::IsItemActive();
        } else {
            ImGui::TextDisabled("Bật AI: VRAM tối thiểu (không áp dụng — máy iGPU)");
        }
    };

    if (ai_configured) {
        render_wake_controls();
    } else if (ImGui::CollapsingHeader("Đánh thức AI Classifier (chưa cấu hình — tùy chọn)")) {
        render_wake_controls();
    }
    ImGui::EndChild();

    ImGui::Spacing();

    ImGui::BeginChild("AdvTimingCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Chu kỳ lấy mẫu & Hết hạn đề xuất");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::SetNextItemWidth(280.0f * sc);
    ImGui::SliderInt("Hết hạn đề xuất AI (giây)", &draft.proposal_timeout_sec, 15, 300);
    any_active |= ImGui::IsItemActive();

    ImGui::SetNextItemWidth(280.0f * sc);
    ImGui::SliderInt("Chu kỳ đo bình thường (ms)", &draft.poll_interval_normal_ms, 500, 5000);
    any_active |= ImGui::IsItemActive();

    ImGui::SetNextItemWidth(280.0f * sc);
    ImGui::SliderInt("Chu kỳ đo SELF_SHED (ms)", &draft.poll_interval_shed_ms, 2000, 15000);
    any_active |= ImGui::IsItemActive();

    ImGui::Spacing();
    ImGui::TextDisabled("Chi tiết Tiny-ML: %.1f KB RAM  |  %.3f ms suy luận  |  telemetry.csv: %.2f MB",
                        static_cast<double>(snap.ml_decision.model_ram_bytes) / 1024.0,
                        snap.ml_decision.inference_ms,
                        snap.ml_stats.telemetry_file_mb);
    ImGui::EndChild();

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.48f, 0.30f, 1.0f));
    if (ImGui::Button("Lưu cài đặt")) {
        ctx.state.enqueue("update_rules", draft, "update_rules");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button("Tải lại")) {
        draft = snap.rules;
    }

    ctx.slider_active = any_active;
}

} // namespace cl::ui
