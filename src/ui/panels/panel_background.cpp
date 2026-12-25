#include "ui/ui_state.hpp"

#include <string>
#include <vector>

namespace cl::ui {

void render_panel_background(UiState& state, const UiSnapshotData& snap) {
    ImGui::TextUnformatted("Quan ly App chay nen (non-foreground, non-system)");
    ImGui::SameLine();
    if (ImGui::Button("Tam dong nhom")) {
        state.enqueue_action("bg_apps", "pause_bg_group", "", nlohmann::json::object(), "Pause bg group");
    }
    ImGui::SameLine();
    if (ImGui::Button("Khoi phuc nhom")) {
        state.enqueue_action("bg_apps", "restore_bg_group", "", nlohmann::json::object(), "Restore bg group");
    }
    if (snap.telemetry.bg_group_paused) {
        ImGui::SameLine();
        draw_badge("[NHOM DANG TAM DONG]", colors::Yellow);
    }

    static const char* kPolicyLabels[] = {"Giu luon (Pin)", "EcoQoS + Trim", "Tam dong khi Gaming/AI"};
    static const char* kPolicyValues[] = {"keep_alive", "eco_trim", "pause_on_heavy"};

    float bg_h = ImGui::GetContentRegionAvail().y * 0.52f;
    if (bg_h < 180.0f) bg_h = 180.0f;

    if (ImGui::BeginTable("BgAppsTable", 6,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, bg_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Ung dung", ImGuiTableColumnFlags_WidthStretch, 1.8f);
        ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_WidthFixed, 64.0f);
        ImGui::TableSetupColumn("RAM (MB)", ImGuiTableColumnFlags_WidthFixed, 84.0f);
        ImGui::TableSetupColumn("CPU %", ImGuiTableColumnFlags_WidthFixed, 64.0f);
        ImGui::TableSetupColumn("Chinh sach", ImGuiTableColumnFlags_WidthFixed, 220.0f);
        ImGui::TableSetupColumn("Nhanh", ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableHeadersRow();

        for (const auto& p : snap.top_processes) {
            if (p.is_foreground || p.is_system_protected || p.category == "game" || p.exe_path.empty()) continue;
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(p.pid));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(p.name.c_str());
            if (p.user_pinned) {
                ImGui::SameLine();
                draw_badge("[PIN]", colors::Yellow);
            }

            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%u", p.pid);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.0f", p.ram_mb);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%.1f", p.cpu_pct);

            ImGui::TableSetColumnIndex(4);
            int idx = (p.bg_policy == "eco_trim") ? 1 : (p.bg_policy == "pause_on_heavy" ? 2 : 0);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##BgPol", &idx, kPolicyLabels, 3)) {
                state.enqueue_action("bg_apps", "set_bg_policy", p.exe_path,
                                     {{"bg_policy", kPolicyValues[idx]}}, "Set bg_policy");
            }

            ImGui::TableSetColumnIndex(5);
            if (ImGui::SmallButton("Trim")) {
                state.enqueue_action("memory", "trim_process", std::to_string(p.pid), {{"pid", p.pid}}, "BG Trim");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(p.is_eco_qos ? "EcoOff" : "Eco")) {
                state.enqueue_action("bg_apps", "set_eco_qos", std::to_string(p.pid),
                                     {{"pid", p.pid}, {"enabled", !p.is_eco_qos}}, "BG EcoQoS");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::TextUnformatted("Startup Apps (HKCU\\...\\Run & StartupApproved)");
    ImGui::SameLine();
    if (ImGui::Button("Lam moi Startup")) {
        state.request_extras_refresh();
    }

    if (ImGui::BeginTable("StartupTable", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, -1.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Ten", ImGuiTableColumnFlags_WidthFixed, 200.0f);
        ImGui::TableSetupColumn("Lenh khoi dong", ImGuiTableColumnFlags_WidthStretch, 2.5f);
        ImGui::TableSetupColumn("Trang thai", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("Thao tac", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < snap.startup_apps.size(); ++i) {
            const auto& s = snap.startup_apps[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(s.name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(s.command.c_str());
            ImGui::TableSetColumnIndex(2);
            draw_badge(s.enabled ? "ENABLED" : "DISABLED", s.enabled ? colors::Green : colors::Gray);
            ImGui::TableSetColumnIndex(3);
            if (ImGui::SmallButton(s.enabled ? "Tat" : "Bat")) {
                state.enqueue_action("bg_apps", "toggle_startup_app", s.name,
                                     {{"name", s.name}, {"enabled", !s.enabled}}, "Toggle startup app");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

} // namespace cl::ui
