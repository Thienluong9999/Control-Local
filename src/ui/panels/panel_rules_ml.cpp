#include "ui/ui_state.hpp"

#include <algorithm>
#include <string>

namespace cl::ui {

namespace {

void render_settings_subtab(UiState& state, const UiSnapshotData& snap) {
    static RulesConfig draft;
    static bool draft_initialized = false;
    static uint64_t last_sync_version = 0;
    static bool osd_slider_active = false;

    if ((!draft_initialized && snap.connected) ||
        (!osd_slider_active && snap.rules_sync_version != last_sync_version)) {
        draft = snap.rules;
        draft_initialized = true;
        last_sync_version = snap.rules_sync_version;
    }

    const double ram_total = (snap.telemetry.ram_total_gb > 2.0) ? snap.telemetry.ram_total_gb : 16.0;
    const float ram_min = 2.0f;
    const float ram_max = (std::max)(4.0f, static_cast<float>(ram_total - 0.5));
    const double vram_total = snap.telemetry.rtx_vram_total_mb;

    // Action bar
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.36f, 0.62f, 1.0f));
    if (ImGui::Button("Tự cân chỉnh theo cấu hình máy")) {
        state.enqueue("calibrate_rules", nlohmann::json::object(), "calibrate_rules");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.48f, 0.30f, 1.0f));
    if (ImGui::Button("Lưu cài đặt")) {
        state.enqueue("update_rules", draft, "update_rules");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button("Tải lại")) {
        draft = snap.rules;
    }
    ImGui::SameLine();
    if (snap.rules.auto_calibrated) {
        draw_badge("[Đã tự cân chỉnh]", colors::Green);
    } else {
        draw_badge("[Chưa tự cân chỉnh]", colors::Yellow);
    }
    ImGui::Spacing();

    // 4 Essential Controls (always visible)
    ImGui::BeginChild("EssentialSettingsCard", ImVec2(0.0f, 218.0f), ImGuiChildFlags_Borders);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Thiết lập cơ bản");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("(RAM máy: %.1f GB%s)",
                        ram_total,
                        vram_total > 500.0 ? "" : " | iGPU-only");
    ImGui::Separator();

    // 1. RAM warn / critical thresholds (auto-ranged to machine RAM)
    ImGui::SetNextItemWidth(340.0f);
    float warn_f = std::clamp(static_cast<float>(draft.ram_warn_gb), ram_min, (std::max)(ram_min, ram_max - 0.5f));
    if (ImGui::SliderFloat("1. RAM Cảnh báo (GB)", &warn_f, ram_min, (std::max)(ram_min, ram_max - 0.5f), "%.1f GB")) {
        draft.ram_warn_gb = warn_f;
        if (draft.ram_critical_gb < draft.ram_warn_gb + 0.5) {
            draft.ram_critical_gb = (std::min)(static_cast<double>(ram_max), draft.ram_warn_gb + 0.5);
        }
    }
    ImGui::SetNextItemWidth(340.0f);
    float crit_min = (std::min)(ram_max, static_cast<float>(draft.ram_warn_gb + 0.5));
    float crit_f = std::clamp(static_cast<float>(draft.ram_critical_gb), crit_min, ram_max);
    if (ImGui::SliderFloat("   RAM Khẩn cấp (GB)", &crit_f, crit_min, ram_max, "%.1f GB")) {
        draft.ram_critical_gb = crit_f;
    }

    // 2. Thermal warning + auto-stop AI
    ImGui::SetNextItemWidth(260.0f);
    float thermal_f = std::clamp(static_cast<float>(draft.thermal_warn_c), 60.0f, 95.0f);
    if (ImGui::SliderFloat("2. Cảnh báo nhiệt dGPU (°C)", &thermal_f, 60.0f, 95.0f, "%.0f °C")) {
        draft.thermal_warn_c = thermal_f;
    }
    ImGui::SameLine(0.0f, 24.0f);
    ImGui::Checkbox("Tự tắt AI khi quá nhiệt", &draft.thermal_auto_stop_ai);

    // 3. AI auto-idle + stop on battery
    ImGui::SetNextItemWidth(260.0f);
    float idle_f = std::clamp(static_cast<float>(draft.ai_auto_idle_mins), 5.0f, 60.0f);
    if (ImGui::SliderFloat("3. Tự tắt AI khi rảnh (phút)", &idle_f, 5.0f, 60.0f, "%.0f phút")) {
        draft.ai_auto_idle_mins = idle_f;
    }
    ImGui::SameLine(0.0f, 24.0f);
    ImGui::Checkbox("Tự tắt AI khi rút sạc", &draft.ai_stop_on_battery);

    // 4. Mini Hardware Bar fullscreen auto-hide
    ImGui::Checkbox("4. Tự ẩn Mini Hardware Bar khi Fullscreen", &draft.hud_auto_hide_fullscreen);
    ImGui::EndChild();

    ImGui::Spacing();

    // Gaming OSD & FPS Card (MSI Afterburner-style customizable overlay)
    ImGui::BeginChild("GamingOsdCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Gaming OSD & FPS (Tùy biến kiểu MSI Afterburner)");
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("(Ctrl+Alt+F bật/tắt · Ctrl+Alt+G đổi kiểu · Ctrl+Alt+Shift+F kéo)");
    ImGui::Separator();

    bool osd_changed = false;
    static int64_t last_osd_drag_send_ms = 0;

    const float sc = (std::max)(1.0f, ImGui::GetFontSize() / 16.5f);

    // Row 1: Core switches + quick actions + 1-click ETW permission badge
    if (ImGui::Checkbox("Bật OSD", &draft.osd.enabled)) osd_changed = true;
    ImGui::SameLine(0.0f, 14.0f * sc);
    if (ImGui::Checkbox("Tự chuyển Game <-> Mini Bar", &draft.osd.auto_switch_on_game)) osd_changed = true;
    ImGui::SameLine(0.0f, 16.0f * sc);
    ImGui::PushStyleColor(ImGuiCol_Button,
                          snap.fps_osd_preview ? ImVec4(0.58f, 0.34f, 0.10f, 1.0f) : ImVec4(0.16f, 0.38f, 0.62f, 1.0f));
    if (ImGui::SmallButton(snap.fps_osd_preview ? "Tắt xem trước" : "Xem trước 10s")) {
        state.enqueue("preview_osd", {{"duration_sec", snap.fps_osd_preview ? 0 : 10}}, "preview_osd");
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton(snap.fps_osd_drag_unlocked ? "Khóa kéo" : "Mở khóa kéo")) {
        state.enqueue("toggle_fps_drag_unlock", {{"unlocked", !snap.fps_osd_drag_unlocked}}, "toggle_fps_drag_unlock");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Reset Avg")) {
        state.enqueue("reset_fps_stats", nlohmann::json::object(), "reset_fps_stats");
    }
    if (!snap.elevated_task_installed) {
        ImGui::SameLine(0.0f, 12.0f * sc);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.44f, 0.10f, 1.0f));
        if (ImGui::SmallButton("Cấp quyền ETW 1 lần")) {
            state.enqueue("install_elevated_task", nlohmann::json::object(), "install_elevated_task");
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", "Cấp quyền 1 lần (Performance Log Users + Task) để đọc FPS qua Windows ETW — an toàn Anti-Cheat, 0 hook/inject");
        }
    }

    ImGui::Spacing();

    // Row 2: 3 presets + layout + corner + opacity + graph mode
    if (ImGui::SmallButton("Mặc định Chỉ FPS")) {
        draft.osd.layout = "card";
        draft.osd.opacity_pct = 72;
        draft.osd.metrics = OsdMetricsConfig{};
        osd_changed = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Đầy đủ kiểu MSI")) {
        draft.osd.layout = "card";
        draft.osd.opacity_pct = 78;
        auto& m = draft.osd.metrics;
        m.show_fps = true;
        m.show_frametime = true;
        m.show_avg_fps = true;
        m.show_low_1pct = true;
        m.show_graph = true;
        m.show_api_and_app = true;
        m.show_gpu_util = true;
        m.show_gpu_temp = true;
        m.show_gpu_vram = true;
        m.show_gpu_power_clock = true;
        m.show_cpu_util = true;
        m.show_cpu_temp = true;
        m.show_cpu_clock = true;
        m.show_ram = true;
        osd_changed = true;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Tối giản")) {
        draft.osd.layout = "minimal";
        draft.osd.opacity_pct = 0;
        auto& m = draft.osd.metrics;
        m.show_fps = true;
        m.show_frametime = true;
        m.show_avg_fps = false;
        m.show_low_1pct = false;
        m.show_graph = false;
        m.show_api_and_app = false;
        m.show_gpu_util = false;
        m.show_gpu_temp = false;
        m.show_gpu_vram = false;
        m.show_gpu_power_clock = false;
        m.show_cpu_util = false;
        m.show_cpu_temp = false;
        m.show_cpu_clock = false;
        m.show_ram = false;
        osd_changed = true;
    }

    ImGui::Spacing();

    const char* layout_labels[] = {"Thẻ kính tối", "Thanh siêu mảnh", "Trong suốt 0%"};
    const char* layout_keys[] = {"card", "strip", "minimal"};
    int lay_idx = (draft.osd.layout == "strip") ? 1 : (draft.osd.layout == "minimal" ? 2 : 0);
    ImGui::SetNextItemWidth(148.0f * sc);
    if (ImGui::Combo("Kiểu", &lay_idx, layout_labels, 3)) {
        draft.osd.layout = layout_keys[lay_idx];
        osd_changed = true;
    }

    ImGui::SameLine(0.0f, 14.0f * sc);
    const char* corner_labels[] = {"Trên - Trái", "Trên - Phải", "Dưới - Trái", "Dưới - Phải", "Tùy chỉnh"};
    const char* corner_keys[] = {"top_left", "top_right", "bottom_left", "bottom_right", "custom"};
    int cor_idx = 0;
    for (int i = 0; i < 5; ++i) {
        if (draft.osd.corner == corner_keys[i]) { cor_idx = i; break; }
    }
    ImGui::SetNextItemWidth(128.0f * sc);
    if (ImGui::Combo("Vị trí", &cor_idx, corner_labels, 5)) {
        draft.osd.corner = corner_keys[cor_idx];
        osd_changed = true;
    }

    ImGui::SameLine(0.0f, 14.0f * sc);
    const char* graph_labels[] = {"Frametime (ms)", "FPS"};
    int gr_idx = (draft.osd.graph_mode == "fps") ? 1 : 0;
    ImGui::SetNextItemWidth(134.0f * sc);
    if (ImGui::Combo("Biểu đồ", &gr_idx, graph_labels, 2)) {
        draft.osd.graph_mode = (gr_idx == 1) ? "fps" : "frametime";
        osd_changed = true;
    }

    ImGui::SetNextItemWidth(220.0f * sc);
    int op = std::clamp(draft.osd.opacity_pct, 0, 90);
    if (ImGui::SliderInt("Độ mờ nền (%)", &op, 0, 90, "%d%%")) {
        draft.osd.opacity_pct = op;
        int64_t now_ms = ui_now_ms();
        if (now_ms - last_osd_drag_send_ms >= 150) {
            last_osd_drag_send_ms = now_ms;
            state.enqueue("update_osd_config", draft.osd, "update_osd_config");
        }
    }
    osd_slider_active = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        osd_changed = true;
    }

    ImGui::Spacing();

    // Row 3: 4-column metric checklist (FPS, GPU, CPU, System)
    if (ImGui::BeginTable("OsdMetricsGrid", 4, ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableSetupColumn("FPS");
        ImGui::TableSetupColumn("GPU");
        ImGui::TableSetupColumn("CPU");
        ImGui::TableSetupColumn("Hệ thống");
        ImGui::TableHeadersRow();
        ImGui::TableNextRow();

        auto& m = draft.osd.metrics;
        ImGui::TableSetColumnIndex(0);
        if (ImGui::Checkbox("FPS hiện tại", &m.show_fps)) osd_changed = true;
        if (ImGui::Checkbox("Frametime (ms)", &m.show_frametime)) osd_changed = true;
        if (ImGui::Checkbox("Average FPS", &m.show_avg_fps)) osd_changed = true;
        if (ImGui::Checkbox("1% Low FPS", &m.show_low_1pct)) osd_changed = true;
        if (ImGui::Checkbox("Biểu đồ mini", &m.show_graph)) osd_changed = true;
        if (ImGui::Checkbox("Nhãn API & Game", &m.show_api_and_app)) osd_changed = true;

        ImGui::TableSetColumnIndex(1);
        if (ImGui::Checkbox("GPU Usage (%)", &m.show_gpu_util)) osd_changed = true;
        if (ImGui::Checkbox("GPU Nhiệt độ (°C)", &m.show_gpu_temp)) osd_changed = true;
        if (ImGui::Checkbox("GPU VRAM (GB)", &m.show_gpu_vram)) osd_changed = true;
        if (ImGui::Checkbox("Công suất & Xung", &m.show_gpu_power_clock)) osd_changed = true;

        ImGui::TableSetColumnIndex(2);
        if (ImGui::Checkbox("CPU Usage (%)", &m.show_cpu_util)) osd_changed = true;
        if (ImGui::Checkbox("CPU Nhiệt độ (°C)", &m.show_cpu_temp)) osd_changed = true;
        if (ImGui::Checkbox("Xung Turbo (GHz)", &m.show_cpu_clock)) osd_changed = true;

        ImGui::TableSetColumnIndex(3);
        if (ImGui::Checkbox("RAM (GB / %)", &m.show_ram)) osd_changed = true;
        if (ImGui::Checkbox("Ẩn Mini Bar khi chơi game", &draft.osd.hide_mini_bar_in_game)) osd_changed = true;

        ImGui::EndTable();
    }

    if (osd_changed) {
        state.enqueue("update_osd_config", draft.osd, "update_osd_config");
    }
    ImGui::EndChild();

    ImGui::Spacing();

    static bool uninstall_purge_data = false;
    bool open_uninstall_modal = false;
    ImGui::BeginChild("PermissionsAndUninstallCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Quyền chạy nền & Gỡ cài đặt");
    ImGui::PopStyleColor();
    ImGui::Separator();

    bool autostart = snap.autostart_enabled;
    if (ImGui::Checkbox("Tự khởi động & chạy nền cùng Windows", &autostart)) {
        state.enqueue("set_autostart", {{"enabled", autostart}}, "set_autostart");
    }
    ImGui::SameLine(0.0f, 20.0f);
    if (snap.elevated_task_installed) {
        draw_badge("[Đã cấp quyền Admin]", colors::Green);
    } else if (ImGui::SmallButton("Cấp quyền Admin (1 lần)")) {
        state.enqueue("install_elevated_task", nlohmann::json::object(), "install_elevated_task");
    }
    ImGui::SameLine(0.0f, 20.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.58f, 0.18f, 0.20f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.72f, 0.22f, 0.24f, 1.0f));
    if (ImGui::SmallButton("Gỡ cài đặt...")) {
        uninstall_purge_data = false;
        open_uninstall_modal = true;
    }
    ImGui::PopStyleColor(2);
    ImGui::EndChild();

    if (open_uninstall_modal) {
        ImGui::OpenPopup("Xác nhận gỡ cài đặt Control Local");
    }
    if (ImGui::BeginPopupModal("Xác nhận gỡ cài đặt Control Local", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Control Local sẽ dừng dịch vụ nền, hủy tự khởi động, gỡ mục GPU Preferences");
        ImGui::TextUnformatted("và xóa tác vụ Admin tùy chọn (nếu đã cài).");
        ImGui::Spacing();
        ImGui::Checkbox("Xóa cả cấu hình & nhật ký của Control Local", &uninstall_purge_data);
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.18f, 0.20f, 1.0f));
        if (ImGui::Button("Gỡ cài đặt ngay")) {
            state.enqueue("uninstall_app", {{"purge_data", uninstall_purge_data}}, "uninstall_app");
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Hủy")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ImGui::Spacing();

    // Compact 1-row Tiny-ML strip
    const auto& s = snap.ml_stats;
    ImGui::BeginChild("TinyMlStrip", ImVec2(0.0f, 44.0f), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::AlignTextToFramePadding();
    ImGui::Text("Tiny-ML v%d (%zu cây, %zu mẫu, %zu nhãn duyệt)",
                s.model_version, s.num_trees, s.telemetry_rows, s.gold_label_rows);
    ImGui::SameLine();
    draw_badge(s.retrain_in_progress ? "[Đang huấn luyện...]" : s.last_retrain_status.c_str(),
               s.retrain_in_progress ? colors::Yellow : colors::Cyan);
    float btn_w = 228.0f;
    float rx = ImGui::GetWindowWidth() - btn_w - 14.0f;
    if (rx > ImGui::GetCursorPosX() + 10.0f) ImGui::SameLine(rx);
    else ImGui::SameLine();
    ImGui::BeginDisabled(s.retrain_in_progress);
    if (ImGui::Button("Huấn luyện lại theo thói quen", ImVec2(btn_w, 26.0f))) {
        state.enqueue("retrain_ml", nlohmann::json::object(), "retrain_ml");
    }
    ImGui::EndDisabled();
    ImGui::EndChild();

    ImGui::Spacing();

    // Collapsed Advanced Settings (closed by default)
    if (ImGui::CollapsingHeader("Nâng cao (Chuyên gia)")) {
        ImGui::BeginChild("AdvancedRulesBox", ImVec2(0.0f, 290.0f), ImGuiChildFlags_Borders);
        float f = 0.0f;

        f = std::clamp(static_cast<float>(draft.self_shed_ram_free_gb), 0.5f, (std::max)(2.0f, static_cast<float>(ram_total * 0.5)));
        if (ImGui::SliderFloat("SELF_SHED RAM trống (GB)", &f, 0.5f, (std::max)(2.0f, static_cast<float>(ram_total * 0.5)), "%.1f GB")) {
            draft.self_shed_ram_free_gb = f;
        }
        f = static_cast<float>(draft.self_shed_gpu_util_pct);
        if (ImGui::SliderFloat("SELF_SHED GPU tải (%)", &f, 50.0f, 99.0f, "%.0f%%")) {
            draft.self_shed_gpu_util_pct = f;
        }
        ImGui::SliderInt("SELF_SHED GPU duy trì (giây)", &draft.self_shed_gpu_sustain_sec, 1, 30);
        ImGui::SliderInt("SELF_SHED trễ phục hồi (giây)", &draft.self_shed_hysteresis_sec, 5, 60);
        ImGui::SliderInt("Duy trì quá nhiệt dGPU (giây)", &draft.thermal_sustain_sec, 3, 30);

        ImGui::Separator();
        ImGui::Checkbox("Tự Trim app nền khi RAM Khẩn cấp", &draft.auto_trim_bg_on_ram_critical);
        f = static_cast<float>(draft.bg_trim_min_mb);
        if (ImGui::SliderFloat("Mức RAM tối thiểu để Trim (MB)", &f, 20.0f, 300.0f, "%.0f MB")) {
            draft.bg_trim_min_mb = f;
        }
        float wake_ram_max = (std::max)(8.0f, static_cast<float>(ram_total * 0.6));
        f = std::clamp(static_cast<float>(draft.wake_ai_min_ram_free_gb), 1.5f, wake_ram_max);
        if (ImGui::SliderFloat("Bật AI: RAM trống tối thiểu (GB)", &f, 1.5f, wake_ram_max, "%.1f GB")) {
            draft.wake_ai_min_ram_free_gb = f;
        }
        if (vram_total > 500.0) {
            float vram_max = static_cast<float>(vram_total);
            f = std::clamp(static_cast<float>(draft.wake_ai_min_vram_free_mb), 500.0f, vram_max);
            if (ImGui::SliderFloat("Bật AI: VRAM trống tối thiểu (MB)", &f, 500.0f, vram_max, "%.0f MB")) {
                draft.wake_ai_min_vram_free_mb = f;
            }
        } else {
            ImGui::TextDisabled("Bật AI: VRAM tối thiểu (không áp dụng — máy iGPU)");
        }

        ImGui::Separator();
        ImGui::SliderInt("Hết hạn đề xuất AI (giây)", &draft.proposal_timeout_sec, 15, 300);
        ImGui::SliderInt("Chu kỳ đo bình thường (ms)", &draft.poll_interval_normal_ms, 500, 5000);
        ImGui::SliderInt("Chu kỳ đo SELF_SHED (ms)", &draft.poll_interval_shed_ms, 2000, 15000);

        ImGui::Separator();
        ImGui::Checkbox("Bật chế độ Flex RAM bất đối xứng (hiển thị Dual-Ch / Single-Ch)", &draft.ram_is_flex_dual);
        if (draft.ram_is_flex_dual) {
            float dual_max = (std::max)(4.0f, ram_max);
            f = std::clamp(static_cast<float>(draft.ram_dual_channel_limit_gb), 0.0f, dual_max);
            if (ImGui::SliderFloat("Ngưỡng Dual-Channel (GB)", &f, 0.0f, dual_max, "%.1f GB")) {
                draft.ram_dual_channel_limit_gb = f;
            }
        }

        ImGui::Separator();
        ImGui::TextDisabled("Chi tiết Tiny-ML: %.1f KB RAM | %.3f ms suy luận | telemetry.csv: %.2f MB",
                            static_cast<double>(snap.ml_decision.model_ram_bytes) / 1024.0,
                            snap.ml_decision.inference_ms,
                            s.telemetry_file_mb);
        ImGui::EndChild();
    }

    // Collapsed Learned App Profiles (closed by default)
    std::string profiles_hdr = "Hồ sơ ứng dụng đã học (" + std::to_string(snap.app_profiles.size()) + ")";
    if (ImGui::CollapsingHeader(profiles_hdr.c_str())) {
        if (ImGui::BeginTable("AppProfilesTable", 9,
                              ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                              ImVec2(0.0f, 240.0f))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Ứng dụng", ImGuiTableColumnFlags_WidthStretch, 2.0f);
            ImGui::TableSetupColumn("Ghim", ImGuiTableColumnFlags_WidthFixed, 78.0f);
            ImGui::TableSetupColumn("Loại", ImGuiTableColumnFlags_WidthFixed, 86.0f);
            ImGui::TableSetupColumn("GPU", ImGuiTableColumnFlags_WidthFixed, 78.0f);
            ImGui::TableSetupColumn("Chính sách", ImGuiTableColumnFlags_WidthFixed, 96.0f);
            ImGui::TableSetupColumn("TB/Đỉnh RAM", ImGuiTableColumnFlags_WidthFixed, 108.0f);
            ImGui::TableSetupColumn("Đỉnh VRAM", ImGuiTableColumnFlags_WidthFixed, 82.0f);
            ImGui::TableSetupColumn("Lượt/Phút", ImGuiTableColumnFlags_WidthFixed, 88.0f);
            ImGui::TableSetupColumn("Giờ chạy", ImGuiTableColumnFlags_WidthFixed, 116.0f);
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
    }
}

} // namespace

void render_panel_settings(UiState& state, const UiSnapshotData& snap, int& subtab_req) {
    if (ImGui::BeginTabBar("SettingsTabs")) {
        ImGuiTabItemFlags f0 = (subtab_req == 0) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        ImGuiTabItemFlags f1 = (subtab_req == 1) ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (subtab_req == 0 || subtab_req == 1) {
            subtab_req = -1;
        }

        if (ImGui::BeginTabItem("Cài đặt", nullptr, f0)) {
            render_settings_subtab(state, snap);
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
