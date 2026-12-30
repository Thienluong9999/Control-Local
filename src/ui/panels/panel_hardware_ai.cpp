#include <algorithm>
#include <string>

#include "ui/panels/local_ai_modals.hpp"
#include "ui/ui_state.hpp"

namespace cl::ui {

void render_panel_hardware_ai(UiState& state, const UiSnapshotData& snap) {
    static char add_exe_buf[512]{};
    static int add_gpu_pref = 2;
    static char scan_dir_buf[512]{};
    static char spark_exe_buf[512]{};

    static ProfileEditorState editor;
    static AiDiscoveryState discovery;
    static DeleteConfirmState delete_confirm;
    static ClassifierModalState classifier_st;

    const float sc = (std::max)(1.0f, ImGui::GetFontSize() / 16.5f);
    const bool ai_configured = is_local_ai_configured(snap.ai_profiles, snap.telemetry);
    const bool classifier_ready = is_ai_classifier_ready(snap.ai_profiles);

    ImGui::TextUnformatted("Phân luồng GPU (HKCU\\Software\\Microsoft\\DirectX\\UserGpuPreferences)");
    ImGui::SetNextItemWidth(320.0f * sc);
    ImGui::InputTextWithHint("##AddExe", "Đường dẫn .exe để ghim (User Pin)...", add_exe_buf, sizeof(add_exe_buf));
    ImGui::SameLine();
    if (ImGui::Button("Chọn .exe...")) {
        std::string picked;
        if (browse_exe_file(picked)) {
            strncpy_s(add_exe_buf, picked.c_str(), _TRUNCATE);
        }
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(185.0f * sc);
    const char* pref_items[] = {"Giữ nguyên hiện tại", "iGPU (Tiết kiệm)", "dGPU (Hiệu năng)"};
    ImGui::Combo("##AddPref", &add_gpu_pref, pref_items, 3);
    ImGui::SameLine();
    if (ImGui::Button("Ghim ứng dụng") && add_exe_buf[0] != '\0') {
        state.enqueue("pin_app", {
            {"exe_path", std::string(add_exe_buf)},
            {"pinned_gpu_pref", add_gpu_pref},
            {"bg_policy", "keep_alive"},
            {"category", add_gpu_pref == 2 ? "game" : ""}
        }, "pin_app");
    }

    ImGui::SetNextItemWidth(320.0f * sc);
    ImGui::InputTextWithHint("##ScanDir", "Thư mục game (VD: D:\\Games)...", scan_dir_buf, sizeof(scan_dir_buf));
    ImGui::SameLine();
    if (ImGui::Button("Quét thư mục game") && scan_dir_buf[0] != '\0') {
        state.enqueue_action("gpu", "scan_game_dir", std::string(scan_dir_buf),
                             {{"dir", std::string(scan_dir_buf)}}, "Scan game dir");
    }
    ImGui::SameLine();
    if (ImGui::Button("Làm mới")) {
        state.request_extras_refresh();
    }

    GameScanState scan = state.copy_game_scan();
    if (scan.open) {
        ImGui::OpenPopup("Kết quả quét thư mục game");
    }
    if (ImGui::BeginPopupModal("Kết quả quét thư mục game", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Tìm thấy %zu file .exe trong: %s", scan.results.size(), scan.last_dir.c_str());
        ImGui::Separator();
        ImGui::BeginChild("ScanList", ImVec2(620.0f * sc, 220.0f * sc), ImGuiChildFlags_Borders);
        for (size_t i = 0; i < scan.results.size(); ++i) {
            bool sel = (i < scan.selected.size()) && (scan.selected[i] != 0);
            if (ImGui::Checkbox(scan.results[i].c_str(), &sel)) {
                state.set_game_scan_selected(i, sel);
            }
        }
        ImGui::EndChild();
        if (ImGui::Button("Ghim các mục đã chọn -> dGPU")) {
            for (size_t i = 0; i < scan.results.size(); ++i) {
                if (i < scan.selected.size() && scan.selected[i]) {
                    state.enqueue("pin_app", {
                        {"exe_path", scan.results[i]},
                        {"pinned_gpu_pref", 2},
                        {"bg_policy", "keep_alive"},
                        {"category", "game"}
                    }, "pin_app");
                }
            }
            state.close_game_scan();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Đóng")) {
            state.close_game_scan();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    const bool has_ai_entries = !snap.ai_profiles.profiles.empty() || !snap.ai_profiles.extensions.empty();
    const bool expand_gpu_table = !ai_configured || !has_ai_entries;
    const float gpu_table_h = expand_gpu_table
                                  ? (std::max)(210.0f * sc, ImGui::GetContentRegionAvail().y - (ai_configured ? 255.0f : 230.0f) * sc)
                                  : (165.0f * sc);
    if (ImGui::BeginTable("GpuPrefsTable", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, gpu_table_h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Ứng dụng (.exe)", ImGuiTableColumnFlags_WidthStretch, 2.6f);
        ImGui::TableSetupColumn("GPU hiện tại", ImGuiTableColumnFlags_WidthFixed, 100.0f * sc);
        ImGui::TableSetupColumn("Khóa", ImGuiTableColumnFlags_WidthFixed, 95.0f * sc);
        ImGui::TableSetupColumn("Đổi GPU", ImGuiTableColumnFlags_WidthFixed, 250.0f * sc);
        ImGui::TableHeadersRow();

        for (size_t i = 0; i < snap.gpu_prefs.size(); ++i) {
            const auto& g = snap.gpu_prefs[i];
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));

            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(g.exe_path.c_str());
            ImGui::TableSetColumnIndex(1);
            draw_badge(gpu_pref_label(g.gpu_pref),
                       g.gpu_pref == 2 ? colors::Purple : (g.gpu_pref == 1 ? colors::Green : colors::TextMuted));
            ImGui::TableSetColumnIndex(2);
            if (g.user_pinned) draw_badge("Đã ghim", colors::Yellow);
            else ImGui::TextDisabled("Tự động");
            ImGui::TableSetColumnIndex(3);
            if (ImGui::SmallButton("iGPU")) {
                state.enqueue_action("gpu", "set_gpu_pref", g.exe_path, {{"gpu_pref", 1}}, "Switch iGPU");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("dGPU")) {
                state.enqueue_action("gpu", "set_gpu_pref", g.exe_path, {{"gpu_pref", 2}}, "Switch dGPU");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Mặc định")) {
                state.enqueue_action("gpu", "set_gpu_pref", g.exe_path, {{"gpu_pref", 0}}, "Switch Default");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(g.user_pinned ? "Bỏ ghim" : "Ghim")) {
                if (g.user_pinned) {
                    state.enqueue("unpin_app", {{"exe_path", g.exe_path}}, "unpin_app");
                } else {
                    state.enqueue("pin_app", {{"exe_path", g.exe_path}, {"pinned_gpu_pref", g.gpu_pref}, {"bg_policy", "keep_alive"}}, "pin_app");
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    ImGui::Spacing();
    float avail_w = ImGui::GetContentRegionAvail().x;
    float left_w = (std::max)(320.0f * sc, (avail_w - 10.0f * sc) * 0.65f);
    float right_w = (std::max)(220.0f * sc, avail_w - left_w - 10.0f * sc);
    float bottom_h = (std::max)((ai_configured && has_ai_entries ? 260.0f : 215.0f) * sc, ImGui::GetContentRegionAvail().y - 4.0f);

    ImGui::BeginChild("CardLocalAi", ImVec2(left_w, bottom_h), ImGuiChildFlags_Borders);
    if (!ai_configured) {
        ImGui::TextUnformatted("Local AI (Tùy chọn)");
        ImGui::Separator();
        ImGui::TextDisabled("Chưa cấu hình — không ảnh hưởng nếu bạn không dùng Local AI.");
        ImGui::Spacing();
        if (ImGui::Button("+ Thêm Model / Script")) {
            begin_add_profile(editor, "gguf");
        }
        ImGui::SameLine();
        if (ImGui::Button("Quét AI trên máy")) {
            begin_ai_discovery(discovery, snap.ai_profiles);
        }
        ImGui::SameLine();
        if (ImGui::Button("Nhập JSON")) {
            import_ai_profiles_dialog(state, snap);
        }
        ImGui::Spacing();
        ImGui::TextDisabled("Tích hợp sẵn cho llama-server (.gguf), Ollama, LM Studio, KoboldCpp, script .bat/.ps1 và công cụ phân loại JSON.");
    } else {
        ImGui::TextUnformatted(has_ai_entries
                                   ? "Local AI & Phần mở rộng (Models / .bat / .ps1)"
                                   : "Quản trị Tài nguyên Local AI (External / Classifier)");
        ImGui::Spacing();
        if (snap.telemetry.ai_managed_running && snap.telemetry.ai_external_running) {
            draw_badge("ĐANG CHẠY", colors::Purple);
            ImGui::SameLine();
            ImGui::Text("ControlLocal quản lý: %s (%.1fp)",
                        snap.telemetry.ai_active_model.c_str(), snap.telemetry.ai_idle_mins);
            draw_badge("Đang chạy bên ngoài (không tự dừng)", colors::Yellow);
        } else if (snap.telemetry.ai_managed_running) {
            draw_badge("ĐANG CHẠY", colors::Purple);
            ImGui::SameLine();
            ImGui::Text("ControlLocal quản lý: %s (%.1fp)",
                        snap.telemetry.ai_active_model.c_str(), snap.telemetry.ai_idle_mins);
        } else if (snap.telemetry.ai_external_running) {
            draw_badge("Đang chạy bên ngoài (không tự dừng)", colors::Yellow);
        } else {
            draw_badge("ĐÃ TẮT", colors::TextMuted);
            if (snap.telemetry.rtx_vram_used_mb >= 100.0) {
                ImGui::SameLine();
                ImGui::TextDisabled("Local AI: 0 MB VRAM | dGPU đang dùng %.0f MB (app khác)",
                                    snap.telemetry.rtx_vram_used_mb);
            }
        }
        if ((snap.telemetry.ai_managed_running || snap.telemetry.ai_external_running) &&
            (snap.telemetry.rtx_vram_used_mb > 0.0 || snap.telemetry.ai_vram_mb > 0.0 || snap.telemetry.non_ai_vram_mb > 0.0)) {
            ImGui::TextDisabled("VRAM: Local AI %.0f MB | App khác %.0f MB | Tổng dGPU %.0f MB",
                                snap.telemetry.ai_vram_mb,
                                snap.telemetry.non_ai_vram_mb,
                                snap.telemetry.rtx_vram_used_mb);
        }
        ImGui::Separator();

        if (ImGui::SmallButton("+ Thêm Model")) begin_add_profile(editor, "gguf");
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Thêm Script")) begin_add_profile(editor, "script");
        ImGui::SameLine();
        if (ImGui::SmallButton("Quét AI")) begin_ai_discovery(discovery, snap.ai_profiles);
        ImGui::SameLine();
        if (ImGui::SmallButton("Cài đặt AI")) begin_classifier_settings(classifier_st, snap.ai_profiles);

        if (ImGui::SmallButton("Nhập JSON")) import_ai_profiles_dialog(state, snap);
        ImGui::SameLine();
        if (ImGui::SmallButton("Xuất JSON")) export_ai_profiles_dialog(state, snap.ai_profiles);
        ImGui::SameLine();
        if (ImGui::SmallButton("Chuẩn bị RAM")) {
            state.enqueue_action("memory", "prepare_for_ai", "", {{"allow_purge_standby", true}}, "Chuẩn bị RAM cho AI");
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Tự động đánh giá RAM trống theo cấu hình máy và dọn app nền nếu cần (bỏ qua nếu đã đủ RAM, giữ nguyên app đang dùng & đã ghim).");
        }
        ImGui::SameLine();

        ImGui::BeginDisabled(!snap.telemetry.ai_managed_running);
        ImGui::PushStyleColor(ImGuiCol_Button,
                              snap.telemetry.ai_managed_running ? ImVec4(0.58f, 0.20f, 0.22f, 1.0f) : ImVec4(0.32f, 0.16f, 0.18f, 1.0f));
        if (ImGui::SmallButton("Dừng AI")) {
            state.enqueue_action("local_ai", "stop_ai", "", nlohmann::json::object(), "Stop AI (managed)");
        }
        ImGui::PopStyleColor();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Chỉ dừng AI do ControlLocal quản lý — không tác động các phiên mở bên ngoài.");
        }
        if (snap.telemetry.ai_external_running) {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.34f, 0.10f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.42f, 0.14f, 1.0f));
            if (ImGui::SmallButton("Dừng cả AI mở ngoài")) {
                ImGui::OpenPopup("Xác nhận dừng tất cả AI");
            }
            ImGui::PopStyleColor(2);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Mở hộp thoại xác nhận trước khi dừng mọi tiến trình llama-server / litellm mở ngoài.");
            }
        }

        if (ImGui::BeginPopupModal("Xác nhận dừng tất cả AI", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextColored(colors::Yellow, "Cảnh báo: Thao tác này sẽ đóng cả phiên AI mở bên ngoài!");
            ImGui::Spacing();
            ImGui::TextWrapped("Tất cả tiến trình llama-server / litellm (bao gồm cả phiên CLI hoặc benchmark chạy thủ công ở cổng ngoài) sẽ bị dừng ngay lập tức.");
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.26f, 0.12f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.86f, 0.34f, 0.16f, 1.0f));
            if (ImGui::Button("Xác nhận dừng tất cả")) {
                state.enqueue_action("local_ai", "stop_ai", "", {{"force_all", true}}, "Stop all AI (force_all)");
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopStyleColor(2);
            ImGui::SameLine();
            if (ImGui::Button("Hủy")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }

        ImGui::Spacing();
        if (!has_ai_entries) {
            ImGui::TextWrapped("Chế độ giám sát tài nguyên: không có profile nội bộ — bảo vệ tự động cho llama-server, Ollama, LM Studio (llmster), KoboldCpp, LiteLLM.");
            ImGui::TextDisabled("CLI 1 dòng cho script ngoài: ControlLocal.exe --prep-ai --model-path <file.gguf> --mode ai_coding");
            ImGui::Spacing();
        } else {
            const float ai_tbl_h = (std::max)(95.0f * sc, ImGui::GetContentRegionAvail().y - (classifier_ready ? 36.0f * sc : 4.0f));
            if (ImGui::BeginTable("AiProfilesTbl", 4,
                                  ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                                  ImVec2(0.0f, ai_tbl_h))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("Bật", ImGuiTableColumnFlags_WidthFixed, 40.0f * sc);
                ImGui::TableSetupColumn("Tên Model / Extension", ImGuiTableColumnFlags_WidthStretch, 2.1f);
                ImGui::TableSetupColumn("Loại", ImGuiTableColumnFlags_WidthFixed, 62.0f * sc);
                ImGui::TableSetupColumn("Thao tác", ImGuiTableColumnFlags_WidthFixed, 288.0f * sc);
                ImGui::TableHeadersRow();

                auto render_entries = [&](const std::vector<AiProfileEntry>& list, bool is_ext) {
                    for (size_t i = 0; i < list.size(); ++i) {
                        const auto& e = list[i];
                        std::string file_err;
                        const bool file_ok = ai_entry_file_ok(e, snap.ai_profiles, &file_err);
                        const int port = parse_port_from_args(e.args);

                        ImGui::TableNextRow();
                        ImGui::PushID((is_ext ? 1000 : 0) + static_cast<int>(i));

                        ImGui::TableSetColumnIndex(0);
                        bool en = e.enabled;
                        if (ImGui::Checkbox("##en", &en)) {
                            const std::string target_id = e.id;
                            const size_t fallback_idx = i;
                            state.enqueue_ai_profiles_update([is_ext, target_id, fallback_idx, en](AiProfilesConfig& updated) {
                                auto& vec = is_ext ? updated.extensions : updated.profiles;
                                size_t idx = target_id.empty() ? fallback_idx : vec.size();
                                if (!target_id.empty()) {
                                    for (size_t k = 0; k < vec.size(); ++k) {
                                        if (vec[k].id == target_id) {
                                            idx = k;
                                            break;
                                        }
                                    }
                                }
                                if (idx >= vec.size()) return false;
                                vec[idx].enabled = en;
                                return true;
                            });
                        }

                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextUnformatted(e.name.empty() ? e.id.c_str() : e.name.c_str());
                        bool name_hovered = ImGui::IsItemHovered();
                        if (port > 0) {
                            ImGui::SameLine();
                            ImGui::TextDisabled(":%d", port);
                            name_hovered |= ImGui::IsItemHovered();
                        }
                        if (!file_ok) {
                            ImGui::SameLine();
                            draw_badge("Thiếu file", colors::Red);
                            name_hovered |= ImGui::IsItemHovered();
                        }
                        if (name_hovered) {
                            const std::string& p = (e.kind == "script") ? e.script_path : e.model_path;
                            ImGui::SetTooltip("%s%s%s",
                                              p.empty() ? "(Chưa gắn đường dẫn)" : p.c_str(),
                                              file_ok ? "" : "\nLỗi: ",
                                              file_ok ? "" : file_err.c_str());
                        }

                        ImGui::TableSetColumnIndex(2);
                        draw_badge(e.kind == "script" ? "Script" : "GGUF", e.kind == "script" ? colors::Cyan : colors::Purple);

                        ImGui::TableSetColumnIndex(3);
                        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * sc, 2.0f * sc));
                        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f * sc, 4.0f * sc));
                        ImGui::BeginDisabled(!e.enabled || !file_ok);
                        if (ImGui::SmallButton("Chạy")) {
                            state.enqueue_action("local_ai", "start_profile", e.id, {{"profile_id", e.id}}, "Start " + e.name);
                        }
                        ImGui::EndDisabled();
                        if (!file_ok && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                            ImGui::SetTooltip("%s", file_err.c_str());
                        }
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Sửa")) {
                            begin_edit_profile(editor, e, is_ext, i);
                        }
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Nhân bản")) {
                            begin_clone_profile(editor, e, snap.ai_profiles);
                        }
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Xuất")) {
                            export_single_ai_entry_dialog(state, e);
                        }
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Xóa")) {
                            delete_confirm.open_req = true;
                            delete_confirm.is_ext = is_ext;
                            delete_confirm.target_id = e.id;
                            delete_confirm.fallback_index = i;
                            delete_confirm.display_name = e.name.empty() ? e.id : e.name;
                        }
                        ImGui::PopStyleVar(2);
                        ImGui::PopID();
                    }
                };
                render_entries(snap.ai_profiles.profiles, false);
                render_entries(snap.ai_profiles.extensions, true);
                ImGui::EndTable();
            }
        }

        if (classifier_ready) {
            ImGui::SetNextItemWidth(-125.0f * sc);
            ImGui::InputTextWithHint("##SparkTestExe", "Thử phân loại AI cho exe_path...", spark_exe_buf, sizeof(spark_exe_buf));
            ImGui::SameLine();
            if (ImGui::Button("Phân loại AI") && spark_exe_buf[0] != '\0') {
                state.enqueue("trigger_ai_classify", {{"exe_path", std::string(spark_exe_buf)}}, "trigger_ai_classify");
            }
        }
    }

    render_profile_editor_modal(state, snap, editor);
    render_ai_discovery_modal(state, snap, discovery);
    render_delete_confirm_modal(state, snap, delete_confirm);
    render_classifier_settings_modal(state, snap, classifier_st);
    ImGui::EndChild();

    ImGui::SameLine();

    ImGui::BeginChild("CardPowerServices", ImVec2(right_w, bottom_h), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Nguồn, Hiển thị & Elevated Helper");
    ImGui::Separator();

    ImGui::Text("Chế độ nguồn: %s", snap.telemetry.active_power_plan.c_str());
    if (ImGui::SmallButton("High Perf")) {
        state.enqueue_action("power", "set_plan", "high_perf", {{"plan", "high_perf"}}, "Power High Perf");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Balanced")) {
        state.enqueue_action("power", "set_plan", "balanced", {{"plan", "balanced"}}, "Power Balanced");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Power Saver")) {
        state.enqueue_action("power", "set_plan", "power_saver", {{"plan", "power_saver"}}, "Power Saver");
    }
    bool trans = snap.telemetry.transparency_enabled;
    if (ImGui::Checkbox("Hiệu ứng trong suốt Windows", &trans)) {
        state.enqueue_action("power", "set_transparency", trans ? "1" : "0", {{"enabled", trans ? 1 : 0}}, "Toggle transparency");
    }

    if (!snap.services.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Dịch vụ tùy chọn (Allowlisted):");
        for (size_t i = 0; i < snap.services.size(); ++i) {
            const auto& svc = snap.services[i];
            ImGui::PushID(static_cast<int>(i));
            bool running = (svc.state == "RUNNING");
            ImGui::Text("%s:", svc.name.c_str());
            ImGui::SameLine(120.0f * sc);
            draw_badge(svc.state.c_str(), running ? colors::Green : colors::Gray);
            ImGui::SameLine(205.0f * sc);
            if (ImGui::SmallButton(running ? "Stop" : "Start")) {
                state.enqueue_action("service", running ? "stop_service" : "start_service",
                                     svc.name, nlohmann::json::object(), "Service toggle");
            }
            ImGui::PopID();
        }
    }

    ImGui::Separator();
    if (ImGui::SmallButton("Xả Standby List")) {
        state.enqueue_action("memory", "purge_standby", "", nlohmann::json::object(), "Purge Standby");
    }
    ImGui::Spacing();
    if (snap.elevated_task_installed) {
        draw_badge("[Elevated Task: Sẵn sàng]", colors::Green);
    } else {
        draw_badge("[Chưa cài Elevated Task]", colors::Yellow);
        if (ImGui::SmallButton("Cài Elevated Task (UAC 1 lần)")) {
            state.enqueue("install_elevated_task", nlohmann::json::object(), "install_elevated_task");
        }
    }
    ImGui::EndChild();
}

} // namespace cl::ui
