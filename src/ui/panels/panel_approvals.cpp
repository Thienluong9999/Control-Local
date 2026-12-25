#include "ui/ui_state.hpp"

#include <string>

namespace cl::ui {

void render_panel_approvals(UiState& state, const UiSnapshotData& snap) {
    ImGui::Text("De xuat Tier-2 tu Spark-X 2.6 4B cho duyet (%zu)", snap.pending_approvals.size());
    ImGui::Separator();

    if (snap.pending_approvals.empty()) {
        ImGui::TextDisabled("Khong co de xuat nao dang cho duyet.");
    } else {
        int64_t now = ui_now_ms();
        for (size_t i = 0; i < snap.pending_approvals.size(); ++i) {
            const auto& p = snap.pending_approvals[i];
            int64_t remain_sec = (p.expires_ms > now) ? (p.expires_ms - now) / 1000 : 0;

            ImGui::PushID(static_cast<int>(i));
            ImGui::BeginChild("ProposalCard", ImVec2(0.0f, 118.0f), ImGuiChildFlags_Borders);

            ImGui::Text("%s/%s  ->  %s",
                        p.request.controller.c_str(),
                        p.request.action.c_str(),
                        p.request.target.c_str());
            ImGui::SameLine();
            ImVec4 cd_col = (remain_sec <= 15) ? colors::Red : colors::Yellow;
            ImGui::PushStyleColor(ImGuiCol_Text, cd_col);
            ImGui::Text("  [Con %llds]", static_cast<long long>(remain_sec));
            ImGui::PopStyleColor();

            ImGui::TextDisabled("Loai: %s  |  Do tin cay: %.0f%%  |  Tier %d",
                                p.app_category.c_str(), p.confidence * 100.0, p.tier);
            ImGui::TextWrapped("Ly do AI: %s", p.reasoning_short.c_str());

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.48f, 0.30f, 1.0f));
            if (ImGui::SmallButton("Duyet")) {
                state.enqueue("approve_proposal", {{"proposal_id", p.proposal_id}}, "approve_proposal");
            }
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.20f, 0.20f, 1.0f));
            if (ImGui::SmallButton("Tu choi")) {
                state.enqueue("reject_proposal", {{"proposal_id", p.proposal_id}}, "reject_proposal");
            }
            ImGui::PopStyleColor();

            ImGui::EndChild();
            ImGui::PopID();
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("Nhat ky hanh dong (logs/audit.jsonl — %zu gan nhat)", snap.audit_recent.size());
    if (ImGui::BeginTable("AuditTable", 8,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, -1.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Gio", ImGuiTableColumnFlags_WidthFixed, 72.0f);
        ImGui::TableSetupColumn("Nguon", ImGuiTableColumnFlags_WidthFixed, 72.0f);
        ImGui::TableSetupColumn("Tier", ImGuiTableColumnFlags_WidthFixed, 44.0f);
        ImGui::TableSetupColumn("Hanh dong", ImGuiTableColumnFlags_WidthFixed, 165.0f);
        ImGui::TableSetupColumn("Target", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("KQ", ImGuiTableColumnFlags_WidthFixed, 48.0f);
        ImGui::TableSetupColumn("Thong diep", ImGuiTableColumnFlags_WidthStretch, 1.8f);
        ImGui::TableSetupColumn("Hoan tac", ImGuiTableColumnFlags_WidthFixed, 86.0f);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < snap.audit_recent.size(); ++i) {
            const auto& a = snap.audit_recent[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(format_time_hhmmss(a.timestamp_ms).c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(a.origin.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("T%d", a.tier);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%s/%s", a.controller.c_str(), a.action.c_str());
            ImGui::TableSetColumnIndex(4);
            ImGui::TextUnformatted(short_basename(a.target).c_str());
            if (!a.target.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", a.target.c_str());
            ImGui::TableSetColumnIndex(5);
            draw_badge(a.ok ? "OK" : "ERR", a.ok ? colors::Green : colors::Red);
            ImGui::TableSetColumnIndex(6);
            ImGui::TextUnformatted(a.message.c_str());
            if (!a.message.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", a.message.c_str());
            ImGui::TableSetColumnIndex(7);
            if (!a.rollback_token.empty() && !a.rolled_back) {
                if (ImGui::SmallButton("Rollback")) {
                    state.enqueue("rollback_action", {
                        {"audit_id", a.id},
                        {"rollback_token", a.rollback_token}
                    }, "rollback_action");
                }
            } else if (a.rolled_back) {
                ImGui::TextDisabled("Da undo");
            } else {
                ImGui::TextDisabled("-");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

} // namespace cl::ui
