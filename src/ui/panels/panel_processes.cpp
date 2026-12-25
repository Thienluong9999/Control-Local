#include "ui/ui_state.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace cl::ui {

namespace {

bool contains_ci(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(),
                          [](unsigned char a, unsigned char b) {
                              return std::tolower(a) == std::tolower(b);
                          });
    return it != haystack.end();
}

} // namespace

void render_panel_processes(UiState& state, const UiSnapshotData& snap) {
    static char search_buf[128]{};
    static bool filter_user_only = false;
    static bool filter_vram_only = false;
    static bool filter_pinned_only = false;
    static uint32_t confirm_kill_pid = 0;
    static std::string confirm_kill_name;
    bool open_kill_modal = false;

    ImGui::SetNextItemWidth(260.0f);
    ImGui::InputTextWithHint("##ProcSearch", "Tim ten tien trinh...", search_buf, sizeof(search_buf));
    ImGui::SameLine();
    ImGui::Checkbox("Chi User apps", &filter_user_only);
    ImGui::SameLine();
    ImGui::Checkbox("Co dung VRAM", &filter_vram_only);
    ImGui::SameLine();
    ImGui::Checkbox("Da Pin", &filter_pinned_only);

    std::string q = search_buf;
    std::vector<const ProcessInfo*> rows;
    rows.reserve(snap.top_processes.size());
    for (const auto& p : snap.top_processes) {
        if (filter_user_only && p.is_system_protected) continue;
        if (filter_vram_only && p.vram_mb <= 0.1) continue;
        if (filter_pinned_only && !p.user_pinned) continue;
        if (!contains_ci(p.name, q) && !contains_ci(p.exe_path, q)) continue;
        rows.push_back(&p);
    }

    ImGui::TextDisabled("Hien thi %zu / %zu tien trinh", rows.size(), snap.top_processes.size());

    ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingFixedFit;

    if (ImGui::BeginTable("ProcTable", 9, flags, ImVec2(0.0f, -1.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Ten", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_WidthFixed, 62.0f);
        ImGui::TableSetupColumn("RAM MB", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending | ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("VRAM MB", ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("CPU %", ImGuiTableColumnFlags_WidthFixed, 62.0f);
        ImGui::TableSetupColumn("GPU Pref", ImGuiTableColumnFlags_WidthFixed, 82.0f);
        ImGui::TableSetupColumn("Loai", ImGuiTableColumnFlags_WidthFixed, 88.0f);
        ImGui::TableSetupColumn("Policy", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("Thao tac", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, 315.0f);
        ImGui::TableHeadersRow();

        if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs && specs->SpecsCount > 0) {
            const auto& sp = specs->Specs[0];
            bool asc = (sp.SortDirection == ImGuiSortDirection_Ascending);
            std::sort(rows.begin(), rows.end(), [&](const ProcessInfo* a, const ProcessInfo* b) {
                int cmp = 0;
                switch (sp.ColumnIndex) {
                    case 0: cmp = a->name.compare(b->name); break;
                    case 1: cmp = (a->pid < b->pid) ? -1 : (a->pid > b->pid ? 1 : 0); break;
                    case 2: cmp = (a->ram_mb < b->ram_mb) ? -1 : (a->ram_mb > b->ram_mb ? 1 : 0); break;
                    case 3: cmp = (a->vram_mb < b->vram_mb) ? -1 : (a->vram_mb > b->vram_mb ? 1 : 0); break;
                    case 4: cmp = (a->cpu_pct < b->cpu_pct) ? -1 : (a->cpu_pct > b->cpu_pct ? 1 : 0); break;
                    case 5: cmp = (a->gpu_pref < b->gpu_pref) ? -1 : (a->gpu_pref > b->gpu_pref ? 1 : 0); break;
                    case 6: cmp = a->category.compare(b->category); break;
                    case 7: cmp = a->bg_policy.compare(b->bg_policy); break;
                    default: break;
                }
                return asc ? (cmp < 0) : (cmp > 0);
            });
        }

        for (const ProcessInfo* pp : rows) {
            const ProcessInfo& p = *pp;
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(p.pid));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(p.name.c_str());
            if (p.is_foreground) { ImGui::SameLine(); draw_badge("[FG]", colors::Cyan); }
            if (p.user_pinned) { ImGui::SameLine(); draw_badge("[PIN]", colors::Yellow); }
            if (p.is_system_protected && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Tien trinh duoc bao ve (he thong / anti-cheat / game / foreground)");
            }

            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%u", p.pid);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.0f", p.ram_mb);
            ImGui::TableSetColumnIndex(3);
            if (p.vram_mb > 0.1) {
                ImGui::PushStyleColor(ImGuiCol_Text, colors::Purple);
                ImGui::Text("%.0f", p.vram_mb);
                ImGui::PopStyleColor();
            } else {
                ImGui::TextDisabled("0");
            }
            ImGui::TableSetColumnIndex(4);
            ImGui::Text("%.1f", p.cpu_pct);
            ImGui::TableSetColumnIndex(5);
            draw_badge(gpu_pref_label(p.gpu_pref),
                       p.gpu_pref == 2 ? colors::Purple : (p.gpu_pref == 1 ? colors::Green : colors::TextMuted));
            ImGui::TableSetColumnIndex(6);
            ImGui::TextUnformatted(p.category.c_str());
            ImGui::TableSetColumnIndex(7);
            ImGui::TextUnformatted(p.bg_policy.c_str());

            ImGui::TableSetColumnIndex(8);
            ImGui::BeginDisabled(p.is_system_protected);
            if (ImGui::SmallButton("Trim")) {
                state.enqueue_action("memory", "trim_process", std::to_string(p.pid), {{"pid", p.pid}}, "Processes Trim");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(p.is_eco_qos ? "EcoOff" : "Eco")) {
                state.enqueue_action("bg_apps", "set_eco_qos", std::to_string(p.pid),
                                     {{"pid", p.pid}, {"enabled", !p.is_eco_qos}}, "Processes EcoQoS");
            }
            ImGui::EndDisabled();

            ImGui::SameLine();
            ImGui::BeginDisabled(p.exe_path.empty());
            if (ImGui::SmallButton("iGPU")) {
                state.enqueue_action("gpu", "set_gpu_pref", p.exe_path, {{"gpu_pref", 1}}, "Set Intel iGPU");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("RTX")) {
                state.enqueue_action("gpu", "set_gpu_pref", p.exe_path, {{"gpu_pref", 2}}, "Set RTX 2050");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(p.user_pinned ? "Unpin" : "Pin")) {
                if (p.user_pinned) {
                    state.enqueue("unpin_app", {{"exe_path", p.exe_path}}, "unpin_app");
                } else {
                    state.enqueue("pin_app", {
                        {"exe_path", p.exe_path},
                        {"pinned_gpu_pref", p.gpu_pref},
                        {"bg_policy", p.bg_policy},
                        {"category", p.category}
                    }, "pin_app");
                }
            }
            ImGui::EndDisabled();

            ImGui::SameLine();
            ImGui::BeginDisabled(p.is_system_protected);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.18f, 0.18f, 1.0f));
            if (ImGui::SmallButton("Kill")) {
                confirm_kill_pid = p.pid;
                confirm_kill_name = p.name;
                open_kill_modal = true;
            }
            ImGui::PopStyleColor();
            ImGui::EndDisabled();
            if (p.is_system_protected && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Bi chan: tien trinh he thong / anti-cheat / game / foreground");
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (open_kill_modal) {
        ImGui::OpenPopup("Xac nhan Kill tien trinh");
    }
    if (ImGui::BeginPopupModal("Xac nhan Kill tien trinh", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Ban co chac muon dong tien trinh:\n%s (PID %u)?",
                    confirm_kill_name.c_str(), confirm_kill_pid);
        ImGui::Spacing();
        if (ImGui::Button("Dong (Kill)", ImVec2(120.0f, 0.0f))) {
            state.enqueue_action("bg_apps", "kill_process", std::to_string(confirm_kill_pid),
                                 {{"pid", confirm_kill_pid}}, "UI Kill Process");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Huy", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

} // namespace cl::ui
