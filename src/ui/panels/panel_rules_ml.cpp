#include "ui/ui_state.hpp"

#include <string>

namespace cl::ui {

void render_panel_rules_ml(UiState& state, const UiSnapshotData& snap) {
    static RulesConfig draft;
    static bool draft_initialized = false;
    if (!draft_initialized && snap.connected) {
        draft = snap.rules;
        draft_initialized = true;
    }

    float left_w = ImGui::GetContentRegionAvail().x * 0.56f;
    if (left_w < 320.0f) left_w = 320.0f;

    // Rules editor
    ImGui::BeginChild("RulesEditor", ImVec2(left_w, 290.0f), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Cau hinh Rules (config/rules.json)");
    ImGui::SameLine();
    if (ImGui::SmallButton("Tai lai tu Daemon")) {
        draft = snap.rules;
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.45f, 0.30f, 1.0f));
    if (ImGui::SmallButton("Luu Rules")) {
        state.enqueue("update_rules", draft, "update_rules");
    }
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::BeginChild("RulesScroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    float f = 0.0f;
    f = static_cast<float>(draft.ram_warn_gb);
    if (ImGui::SliderFloat("RAM Warn (GB)", &f, 10.0f, 22.0f, "%.1f GB")) draft.ram_warn_gb = f;
    f = static_cast<float>(draft.ram_critical_gb);
    if (ImGui::SliderFloat("RAM Critical (GB)", &f, 14.0f, 23.0f, "%.1f GB")) draft.ram_critical_gb = f;
    f = static_cast<float>(draft.self_shed_ram_free_gb);
    if (ImGui::SliderFloat("SELF_SHED RAM Free (GB)", &f, 1.0f, 6.0f, "%.1f GB")) draft.self_shed_ram_free_gb = f;
    f = static_cast<float>(draft.self_shed_gpu_util_pct);
    if (ImGui::SliderFloat("SELF_SHED GPU Util (%)", &f, 50.0f, 99.0f, "%.0f%%")) draft.self_shed_gpu_util_pct = f;
    ImGui::SliderInt("SELF_SHED GPU Sustain (s)", &draft.self_shed_gpu_sustain_sec, 1, 30);
    ImGui::SliderInt("SELF_SHED Hysteresis (s)", &draft.self_shed_hysteresis_sec, 5, 60);
    f = static_cast<float>(draft.thermal_warn_c);
    if (ImGui::SliderFloat("Thermal Warn (C)", &f, 65.0f, 95.0f, "%.0f C")) draft.thermal_warn_c = f;
    ImGui::SliderInt("Thermal Sustain (s)", &draft.thermal_sustain_sec, 3, 30);
    ImGui::Checkbox("Tu dong tat AI khi qua nhiet", &draft.thermal_auto_stop_ai);
    f = static_cast<float>(draft.ai_auto_idle_mins);
    if (ImGui::SliderFloat("AI Auto-Idle (phut)", &f, 5.0f, 60.0f, "%.0f phut")) draft.ai_auto_idle_mins = f;
    ImGui::Checkbox("Tu dong tat AI khi rut sac (Battery)", &draft.ai_stop_on_battery);
    ImGui::Checkbox("Tu dong Trim app nen khi RAM Critical", &draft.auto_trim_bg_on_ram_critical);
    f = static_cast<float>(draft.bg_trim_min_mb);
    if (ImGui::SliderFloat("BG Trim Min (MB)", &f, 20.0f, 300.0f, "%.0f MB")) draft.bg_trim_min_mb = f;
    f = static_cast<float>(draft.wake_ai_min_ram_free_gb);
    if (ImGui::SliderFloat("Wake AI Min RAM Free (GB)", &f, 3.0f, 12.0f, "%.1f GB")) draft.wake_ai_min_ram_free_gb = f;
    f = static_cast<float>(draft.wake_ai_min_vram_free_mb);
    if (ImGui::SliderFloat("Wake AI Min VRAM Free (MB)", &f, 1500.0f, 3800.0f, "%.0f MB")) draft.wake_ai_min_vram_free_mb = f;
    ImGui::SliderInt("Proposal Timeout (s)", &draft.proposal_timeout_sec, 15, 300);
    ImGui::SliderInt("Poll Normal (ms)", &draft.poll_interval_normal_ms, 500, 5000);
    ImGui::SliderInt("Poll SELF_SHED (ms)", &draft.poll_interval_shed_ms, 2000, 15000);
    ImGui::Checkbox("Tu dong an Mini Bar khi Exclusive Fullscreen", &draft.hud_auto_hide_fullscreen);
    ImGui::EndChild();
    ImGui::EndChild();

    ImGui::SameLine();

    // Tiny-ML stats
    ImGui::BeginChild("MlStatsCard", ImVec2(0.0f, 290.0f), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Tiny-ML Gatekeeper Stats");
    ImGui::Separator();
    const auto& s = snap.ml_stats;
    ImGui::Text("Model version: v%d", s.model_version);
    ImGui::Text("So cay GBDT (trees): %zu", s.num_trees);
    ImGui::Text("Bo nho RAM model: %.1f KB", static_cast<double>(snap.ml_decision.model_ram_bytes) / 1024.0);
    ImGui::Text("Do tre suy luan: %.3f ms", snap.ml_decision.inference_ms);
    ImGui::Separator();
    ImGui::Text("telemetry.csv rows: %zu", s.telemetry_rows);
    ImGui::Text("Gold Label (5x) rows: %zu", s.gold_label_rows);
    ImGui::Text("Dung luong file CSV: %.2f MB", s.telemetry_file_mb);
    ImGui::Separator();
    ImGui::Text("Trang thai Retrain:");
    ImGui::SameLine();
    draw_badge(s.retrain_in_progress ? "DANG CHAY..." : s.last_retrain_status.c_str(),
               s.retrain_in_progress ? colors::Yellow : colors::Cyan);
    ImGui::Spacing();
    ImGui::BeginDisabled(s.retrain_in_progress);
    if (ImGui::Button("Huan luyen lai Tiny-ML (Retrain)", ImVec2(-1.0f, 34.0f))) {
        state.enqueue("retrain_ml", nlohmann::json::object(), "retrain_ml");
    }
    ImGui::EndDisabled();
    ImGui::EndChild();

    ImGui::Spacing();
    ImGui::Text("Ho so ung dung da hoc (app_profiles.json — %zu muc)", snap.app_profiles.size());
    if (ImGui::BeginTable("AppProfilesTable", 9,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, -1.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Ung dung", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("User Pin", ImGuiTableColumnFlags_WidthFixed, 76.0f);
        ImGui::TableSetupColumn("Loai", ImGuiTableColumnFlags_WidthFixed, 86.0f);
        ImGui::TableSetupColumn("GPU", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Policy", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("Avg/Peak RAM", ImGuiTableColumnFlags_WidthFixed, 108.0f);
        ImGui::TableSetupColumn("Peak VRAM", ImGuiTableColumnFlags_WidthFixed, 82.0f);
        ImGui::TableSetupColumn("Launch/Min", ImGuiTableColumnFlags_WidthFixed, 88.0f);
        ImGui::TableSetupColumn("Gio chay", ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < snap.app_profiles.size(); ++i) {
            const auto& ap = snap.app_profiles[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(short_basename(ap.exe_path).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", ap.exe_path.c_str());

            ImGui::TableSetColumnIndex(1);
            if (ImGui::SmallButton(ap.user_pinned ? "Unpin" : "Pin")) {
                if (ap.user_pinned) {
                    state.enqueue("unpin_app", {{"exe_path", ap.exe_path}}, "unpin_app");
                } else {
                    state.enqueue("pin_app", {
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
            ImGui::TextUnformatted(ap.bg_policy.c_str());
            ImGui::TableSetColumnIndex(5);
            ImGui::Text("%.0f / %.0f MB", ap.avg_ram_mb, ap.peak_ram_mb);
            ImGui::TableSetColumnIndex(6);
            ImGui::Text("%.0f MB", ap.peak_vram_mb);
            ImGui::TableSetColumnIndex(7);
            ImGui::Text("%u / %.0fm", ap.launch_count, ap.total_active_mins);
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
}

} // namespace cl::ui
