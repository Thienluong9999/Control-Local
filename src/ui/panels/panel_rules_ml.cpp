#include "ui/settings/settings_registry.hpp"

#include <algorithm>
#include <string>

namespace cl::ui {

namespace {

void render_settings_hub(UiState& state, const UiSnapshotData& snap, std::string& settings_section_req) {
    static RulesConfig draft;
    static bool draft_initialized = false;
    static uint64_t last_sync_version = 0;
    static bool slider_active = false;
    static int active_mod_idx = 0;

    if ((!draft_initialized && snap.connected) ||
        (!slider_active && snap.rules_sync_version != last_sync_version)) {
        draft = snap.rules;
        draft_initialized = true;
        last_sync_version = snap.rules_sync_version;
    }

    const auto& mods = all_settings_modules();
    if (!settings_section_req.empty()) {
        active_mod_idx = find_settings_module_index(settings_section_req);
        settings_section_req.clear();
    }
    if (active_mod_idx < 0 || active_mod_idx >= static_cast<int>(mods.size())) {
        active_mod_idx = 0;
    }

    const float sc = (std::max)(1.0f, ImGui::GetFontSize() / 16.5f);

    // Left module navigation column
    ImGui::BeginChild("SettingsModuleNav", ImVec2(194.0f * sc, 0.0f), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::TextMuted);
    ImGui::TextUnformatted("NHÓM CÀI ĐẶT");
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Spacing();

    for (int i = 0; i < static_cast<int>(mods.size()); ++i) {
        const bool selected = (i == active_mod_idx);
        ImGui::PushID(i);
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.14f, 0.34f, 0.56f, 0.92f));
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.18f, 0.40f, 0.64f, 0.95f));
            ImGui::PushStyleColor(ImGuiCol_Text, colors::TextPrimary);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.18f, 0.24f, 0.34f, 0.70f));
            ImGui::PushStyleColor(ImGuiCol_Text, colors::TextMuted);
        }

        const ImVec2 pos = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##ModItem", selected, 0, ImVec2(0.0f, 44.0f * sc))) {
            active_mod_idx = i;
            slider_active = false;
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (selected) {
            dl->AddRectFilled(ImVec2(pos.x, pos.y + 4.0f * sc),
                              ImVec2(pos.x + 3.0f * sc, pos.y + 40.0f * sc),
                              ImGui::GetColorU32(colors::Cyan), 2.0f * sc);
        }
        const float tx = pos.x + 10.0f * sc;
        dl->AddText(ImVec2(tx, pos.y + 4.0f * sc),
                    ImGui::GetColorU32(selected ? colors::TextPrimary : ImVec4(0.82f, 0.86f, 0.92f, 1.0f)),
                    mods[i].title);
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.82f,
                    ImVec2(tx, pos.y + 23.0f * sc),
                    ImGui::GetColorU32(colors::TextMuted),
                    mods[i].subtitle);

        ImGui::PopStyleColor(3);
        ImGui::PopID();
    }
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 10.0f * sc);

    // Right column renders only the active module
    ImGui::BeginChild("SettingsModuleBody", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    SettingsContext ctx{state, snap, draft, sc, slider_active};
    mods[active_mod_idx].render(ctx);
    ImGui::EndChild();
}

} // namespace

void render_panel_settings(UiState& state, const UiSnapshotData& snap,
                           int& subtab_req, std::string& settings_section_req) {
    if (ImGui::BeginTabBar("SettingsTabs")) {
        ImGuiTabItemFlags f0 = (subtab_req == 0) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        ImGuiTabItemFlags f1 = (subtab_req == 1) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (subtab_req == 0 || subtab_req == 1) {
            subtab_req = -1;
        }

        if (ImGui::BeginTabItem("Cài đặt", nullptr, f0)) {
            render_settings_hub(state, snap, settings_section_req);
            ImGui::EndTabItem();
        }

        std::string tab1_label = snap.pending_approvals.empty()
            ? std::string("Duyệt AI & Nhật ký###ApprovalsTab")
            : ("Duyệt AI & Nhật ký [" + std::to_string(snap.pending_approvals.size()) + "]###ApprovalsTab");
        if (ImGui::BeginTabItem(tab1_label.c_str(), nullptr, f1)) {
            render_approvals_subtab(state, snap);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

} // namespace cl::ui
