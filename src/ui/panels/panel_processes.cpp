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

void render_running_subtab(UiState& state, const UiSnapshotData& snap) {
    static char search_buf[128]{};
    static bool filter_user_only = false;
    static bool filter_bg_only = false;
    static bool filter_vram_only = false;
    static bool filter_pinned_only = false;
    static uint32_t confirm_kill_pid = 0;
    static std::string confirm_kill_name;
    bool open_kill_modal = false;

    static const char* kPolicyLabels[] = {"Giữ", "Eco+Trim", "Tạm đóng"};
    static const char* kPolicyValues[] = {"keep_alive", "eco_trim", "pause_on_heavy"};

    // Row 1: Search & quick filters
    ImGui::SetNextItemWidth(250.0f);
    ImGui::InputTextWithHint("##ProcSearch", "Tìm tên ứng dụng hoặc đường dẫn...", search_buf, sizeof(search_buf));
    ImGui::SameLine();
    ImGui::Checkbox("Chỉ User apps", &filter_user_only);
    ImGui::SameLine();
    ImGui::Checkbox("Chỉ App nền", &filter_bg_only);
    ImGui::SameLine();
    ImGui::Checkbox("Dùng VRAM", &filter_vram_only);
    ImGui::SameLine();
    ImGui::Checkbox("Đã ghim", &filter_pinned_only);

    // Row 2: Background group controls
    if (ImGui::SmallButton("Tạm đóng nhóm nền")) {
        state.enqueue_action("bg_apps", "pause_bg_group", "", nlohmann::json::object(), "Pause bg group");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Khôi phục nhóm")) {
        state.enqueue_action("bg_apps", "restore_bg_group", "", nlohmann::json::object(), "Restore bg group");
    }
    if (snap.telemetry.bg_group_paused) {
        ImGui::SameLine();
        draw_badge("[Nhóm nền đang tạm đóng]", colors::Yellow);
    }

    std::string q = search_buf;
    std::vector<const ProcessInfo*> rows;
    rows.reserve(snap.top_processes.size());
    for (const auto& p : snap.top_processes) {
        bool is_bg_eligible = (!p.is_foreground && !p.is_system_protected && p.category != "game" && !p.exe_path.empty());
        if (filter_user_only && p.is_system_protected) continue;
        if (filter_bg_only && !is_bg_eligible) continue;
        if (filter_vram_only && p.vram_mb <= 0.1) continue;
        if (filter_pinned_only && !p.user_pinned) continue;
        if (!contains_ci(p.name, q) && !contains_ci(p.exe_path, q)) continue;
        rows.push_back(&p);
    }

    ImGui::SameLine();
    ImGui::TextDisabled("  |  Hiển thị %zu / %zu tiến trình", rows.size(), snap.top_processes.size());

    ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                            ImGuiTableFlags_Sortable | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_SizingFixedFit;

    if (ImGui::BeginTable("ProcTable", 9, flags, ImVec2(0.0f, -1.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Tên", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("PID", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("RAM MB", ImGuiTableColumnFlags_DefaultSort | ImGuiTableColumnFlags_PreferSortDescending | ImGuiTableColumnFlags_WidthFixed, 76.0f);
        ImGui::TableSetupColumn("VRAM MB", ImGuiTableColumnFlags_WidthFixed, 76.0f);
        ImGui::TableSetupColumn("CPU %", ImGuiTableColumnFlags_WidthFixed, 58.0f);
        ImGui::TableSetupColumn("GPU", ImGuiTableColumnFlags_WidthFixed, 74.0f);
        ImGui::TableSetupColumn("Loại", ImGuiTableColumnFlags_WidthFixed, 84.0f);
        ImGui::TableSetupColumn("Chính sách", ImGuiTableColumnFlags_WidthFixed, 108.0f);
        ImGui::TableSetupColumn("Thao tác", ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed, 340.0f);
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
            bool is_bg_eligible = (!p.is_foreground && !p.is_system_protected && p.category != "game" && !p.exe_path.empty());

            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(p.pid));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(p.name.c_str());
            if (p.is_foreground) { ImGui::SameLine(); draw_badge("[FG]", colors::Cyan); }
            if (p.user_pinned) { ImGui::SameLine(); draw_badge("[PIN]", colors::Yellow); }
            if (p.is_system_protected && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Tiến trình được bảo vệ (hệ thống / anti-cheat / game / foreground)");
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
            if (is_bg_eligible) {
                int idx = (p.bg_policy == "eco_trim") ? 1 : (p.bg_policy == "pause_on_heavy" ? 2 : 0);
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::Combo("##BgPol", &idx, kPolicyLabels, 3)) {
                    state.enqueue_action("bg_apps", "set_bg_policy", p.exe_path,
                                         {{"bg_policy", kPolicyValues[idx]}}, "Set bg_policy");
                }
            } else {
                ImGui::TextDisabled("%s", p.is_foreground ? "Đang dùng" : (p.category == "game" ? "Game" : "Bảo vệ"));
            }

            ImGui::TableSetColumnIndex(8);
            ImGui::BeginDisabled(p.is_system_protected);
            if (ImGui::SmallButton("Trim")) {
                state.enqueue_action("memory", "trim_process", std::to_string(p.pid), {{"pid", p.pid}}, "Apps Trim");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(p.is_eco_qos ? "Bỏ Eco" : "Eco")) {
                state.enqueue_action("bg_apps", "set_eco_qos", std::to_string(p.pid),
                                     {{"pid", p.pid}, {"enabled", !p.is_eco_qos}}, "Apps EcoQoS");
            }
            ImGui::EndDisabled();

            ImGui::SameLine();
            ImGui::BeginDisabled(p.exe_path.empty());
            if (ImGui::SmallButton("iGPU")) {
                state.enqueue_action("gpu", "set_gpu_pref", p.exe_path, {{"gpu_pref", 1}}, "Set iGPU");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("dGPU")) {
                state.enqueue_action("gpu", "set_gpu_pref", p.exe_path, {{"gpu_pref", 2}}, "Set dGPU");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(p.user_pinned ? "Bỏ ghim" : "Ghim")) {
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
            if (ImGui::SmallButton("Đóng")) {
                confirm_kill_pid = p.pid;
                confirm_kill_name = p.name;
                open_kill_modal = true;
            }
            ImGui::PopStyleColor();
            ImGui::EndDisabled();
            if (p.is_system_protected && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Bị chặn: tiến trình hệ thống / anti-cheat / game / foreground");
            }

            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (open_kill_modal) {
        ImGui::OpenPopup("Xác nhận đóng tiến trình");
    }
    if (ImGui::BeginPopupModal("Xác nhận đóng tiến trình", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Bạn có chắc muốn đóng tiến trình:\n%s (PID %u)?",
                    confirm_kill_name.c_str(), confirm_kill_pid);
        ImGui::Spacing();
        if (ImGui::Button("Đóng ngay", ImVec2(120.0f, 0.0f))) {
            state.enqueue_action("bg_apps", "kill_process", std::to_string(confirm_kill_pid),
                                 {{"pid", confirm_kill_pid}}, "UI Kill Process");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Hủy", ImVec2(100.0f, 0.0f))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void render_panel_apps(UiState& state, const UiSnapshotData& snap) {
    if (ImGui::BeginTabBar("AppsTabs")) {
        if (ImGui::BeginTabItem("Đang chạy")) {
            render_running_subtab(state, snap);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Khởi động")) {
            render_startup_subtab(state, snap);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}

} // namespace cl::ui
