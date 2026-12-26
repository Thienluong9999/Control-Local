#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <string>

#include "common/win_utils.hpp"
#include "ui/ui_state.hpp"

namespace cl::ui {

namespace {

bool browse_file_filter(std::string& out_path, const wchar_t* filter) {
    wchar_t buf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        out_path = win::wide_to_utf8(buf);
        return true;
    }
    return false;
}

bool browse_exe_file(std::string& out_path) {
    return browse_file_filter(out_path, L"Executables (*.exe)\0*.exe\0All Files (*.*)\0*.*\0");
}

bool browse_gguf_file(std::string& out_path) {
    return browse_file_filter(out_path, L"GGUF Models (*.gguf)\0*.gguf\0All Files (*.*)\0*.*\0");
}

bool browse_script_file(std::string& out_path) {
    return browse_file_filter(out_path, L"Scripts & Launchers (*.bat;*.cmd;*.ps1;*.exe)\0*.bat;*.cmd;*.ps1;*.exe\0All Files (*.*)\0*.*\0");
}

std::string slugify_id(const std::string& name, const char* prefix) {
    std::string out;
    for (unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (c == ' ' || c == '-' || c == '_') out.push_back('_');
    }
    if (out.empty()) out = win::generate_id(prefix);
    return out;
}

void launch_install_elevated_task(UiState& state) {
    auto script = win::project_root() / "scripts" / "install_elevated_task.ps1";
    std::wstring params = L"-NoProfile -ExecutionPolicy Bypass -File \"" + script.wstring() + L"\"";
    HINSTANCE res = ShellExecuteW(nullptr, L"runas", L"powershell.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<intptr_t>(res) > 32) {
        state.push_toast("Đã mở trình cài đặt Elevated Task (UAC). Chờ vài giây để cập nhật.", true);
    } else {
        state.push_toast("Không thể mở UAC để cài Elevated Task.", false);
    }
}

} // namespace

void render_panel_hardware_ai(UiState& state, const UiSnapshotData& snap) {
    static char add_exe_buf[512]{};
    static int add_gpu_pref = 2;
    static char scan_dir_buf[512]{};
    static char spark_exe_buf[512]{};

    // Modal buffers for adding dynamic GGUF model / Script extension / Classifier settings
    static char new_name_buf[128]{};
    static char new_path_buf[512]{};
    static char new_args_buf[512]{};
    static bool new_show_console = false;

    static char cfg_llama_buf[512]{};
    static char cfg_cls_model_buf[512]{};
    static char cfg_cls_args_buf[512]{};
    static int cfg_cls_port = 8089;
    static bool cfg_cls_enabled = true;

    // Section 1: GPU Routing
    ImGui::TextUnformatted("Phân luồng GPU (HKCU\\Software\\Microsoft\\DirectX\\UserGpuPreferences)");
    ImGui::SetNextItemWidth(320.0f);
    ImGui::InputTextWithHint("##AddExe", "Đường dẫn .exe để ghim (User Pin)...", add_exe_buf, sizeof(add_exe_buf));
    ImGui::SameLine();
    if (ImGui::Button("Chọn .exe...")) {
        std::string picked;
        if (browse_exe_file(picked)) {
            strncpy_s(add_exe_buf, picked.c_str(), _TRUNCATE);
        }
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(185.0f);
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

    ImGui::SetNextItemWidth(320.0f);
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
        ImGui::BeginChild("ScanList", ImVec2(620.0f, 220.0f), ImGuiChildFlags_Borders);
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

    if (ImGui::BeginTable("GpuPrefsTable", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, 165.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Ứng dụng (.exe)", ImGuiTableColumnFlags_WidthStretch, 2.6f);
        ImGui::TableSetupColumn("GPU hiện tại", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("Khóa", ImGuiTableColumnFlags_WidthFixed, 95.0f);
        ImGui::TableSetupColumn("Đổi GPU", ImGuiTableColumnFlags_WidthFixed, 250.0f);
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
    float left_w = std::max(320.0f, (avail_w - 10.0f) * 0.62f);
    float right_w = std::max(220.0f, avail_w - left_w - 10.0f);
    float bottom_h = std::max(230.0f, ImGui::GetContentRegionAvail().y - 4.0f);

    // Section 2: Local AI & Extensions (Dynamic, Plug-and-Play)
    ImGui::BeginChild("CardLocalAi", ImVec2(left_w, bottom_h), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Local AI & Phần mở rộng (Models / .bat / .ps1)");
    ImGui::SameLine();
    if (snap.telemetry.ai_running) {
        draw_badge("ĐANG CHẠY", colors::Purple);
        ImGui::SameLine();
        ImGui::Text("%s (%.1fp)", snap.telemetry.ai_active_model.c_str(), snap.telemetry.ai_idle_mins);
    } else {
        draw_badge("ĐÃ TẮT (0 MB VRAM)", colors::TextMuted);
    }
    ImGui::Separator();

    if (ImGui::SmallButton("+ Thêm Model (.gguf)")) {
        new_name_buf[0] = '\0';
        new_path_buf[0] = '\0';
        strncpy_s(new_args_buf, "--host 127.0.0.1 --port 8080 -ngl 99 -c 16384 -ctk q4_0 -ctv q4_0 -fa on --jinja --temp 0.3", _TRUNCATE);
        new_show_console = false;
        ImGui::OpenPopup("Thêm Model GGUF");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("+ Thêm Script / .bat")) {
        new_name_buf[0] = '\0';
        new_path_buf[0] = '\0';
        new_args_buf[0] = '\0';
        new_show_console = true;
        ImGui::OpenPopup("Thêm Script Extension");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Cài đặt AI & Classifier")) {
        strncpy_s(cfg_llama_buf, snap.ai_profiles.llama_server_exe.c_str(), _TRUNCATE);
        strncpy_s(cfg_cls_model_buf, snap.ai_profiles.classifier.model_path.c_str(), _TRUNCATE);
        strncpy_s(cfg_cls_args_buf, snap.ai_profiles.classifier.extra_args.c_str(), _TRUNCATE);
        cfg_cls_port = snap.ai_profiles.classifier.port > 0 ? snap.ai_profiles.classifier.port : 8089;
        cfg_cls_enabled = snap.ai_profiles.classifier.enabled;
        ImGui::OpenPopup("Cài đặt Local AI & Classifier");
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.58f, 0.20f, 0.22f, 1.0f));
    if (ImGui::SmallButton("Stop AI")) {
        state.enqueue_action("local_ai", "stop_ai", "", nlohmann::json::object(), "Stop AI");
    }
    ImGui::PopStyleColor();

    // Dynamic list of Models + Extensions with Enable toggle, Run, and Delete
    ImGui::Spacing();
    if (ImGui::BeginTable("AiProfilesTbl", 4,
                          ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY,
                          ImVec2(0.0f, std::max(105.0f, bottom_h - 115.0f)))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Bật", ImGuiTableColumnFlags_WidthFixed, 34.0f);
        ImGui::TableSetupColumn("Tên Model / Extension", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Loại", ImGuiTableColumnFlags_WidthFixed, 68.0f);
        ImGui::TableSetupColumn("Thao tác", ImGuiTableColumnFlags_WidthFixed, 108.0f);
        ImGui::TableHeadersRow();

        auto render_entries = [&](const std::vector<AiProfileEntry>& list, bool is_ext) {
            for (size_t i = 0; i < list.size(); ++i) {
                const auto& e = list[i];
                ImGui::TableNextRow();
                ImGui::PushID((is_ext ? 1000 : 0) + static_cast<int>(i));

                ImGui::TableSetColumnIndex(0);
                bool en = e.enabled;
                if (ImGui::Checkbox("##en", &en)) {
                    AiProfilesConfig updated = snap.ai_profiles;
                    auto& vec = is_ext ? updated.extensions : updated.profiles;
                    if (i < vec.size()) {
                        vec[i].enabled = en;
                        state.enqueue("save_ai_profiles", nlohmann::json(updated), "save_ai_profiles");
                    }
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(e.name.empty() ? e.id.c_str() : e.name.c_str());
                if (ImGui::IsItemHovered()) {
                    const std::string& p = (e.kind == "script") ? e.script_path : e.model_path;
                    ImGui::SetTooltip("%s", p.empty() ? "(Chưa gắn đường dẫn)" : p.c_str());
                }
                ImGui::TableSetColumnIndex(2);
                draw_badge(e.kind == "script" ? "Script" : "GGUF", e.kind == "script" ? colors::Cyan : colors::Purple);
                ImGui::TableSetColumnIndex(3);
                ImGui::BeginDisabled(!e.enabled);
                if (ImGui::SmallButton("Chạy")) {
                    state.enqueue_action("local_ai", "start_profile", e.id, {{"profile_id", e.id}}, "Start " + e.name);
                }
                ImGui::EndDisabled();
                ImGui::SameLine();
                if (ImGui::SmallButton("Xóa")) {
                    AiProfilesConfig updated = snap.ai_profiles;
                    auto& vec = is_ext ? updated.extensions : updated.profiles;
                    if (i < vec.size()) {
                        vec.erase(vec.begin() + static_cast<ptrdiff_t>(i));
                        state.enqueue("save_ai_profiles", nlohmann::json(updated), "save_ai_profiles");
                    }
                }
                ImGui::PopID();
            }
        };
        render_entries(snap.ai_profiles.profiles, false);
        render_entries(snap.ai_profiles.extensions, true);
        ImGui::EndTable();
    }

    ImGui::SetNextItemWidth(-125.0f);
    ImGui::InputTextWithHint("##SparkTestExe", "Thử phân loại AI cho exe_path...", spark_exe_buf, sizeof(spark_exe_buf));
    ImGui::SameLine();
    if (ImGui::Button("Phân loại AI") && spark_exe_buf[0] != '\0') {
        state.enqueue("trigger_ai_classify", {{"exe_path", std::string(spark_exe_buf)}}, "trigger_ai_classify");
    }

    // Popup: Add GGUF Model
    if (ImGui::BeginPopupModal("Thêm Model GGUF", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(colors::Yellow, "Khuyến nghị: Dùng model 3B-8B chuyên gọi tool / JSON cho phân loại nhanh.");
        ImGui::InputText("Tên hiển thị", new_name_buf, sizeof(new_name_buf));
        ImGui::InputText("File .gguf", new_path_buf, sizeof(new_path_buf));
        ImGui::SameLine();
        if (ImGui::Button("Chọn .gguf...")) {
            std::string p;
            if (browse_gguf_file(p)) strncpy_s(new_path_buf, p.c_str(), _TRUNCATE);
        }
        ImGui::InputText("Cờ llama-server", new_args_buf, sizeof(new_args_buf));
        ImGui::Checkbox("Hiện cửa sổ console", &new_show_console);
        if (ImGui::Button("Lưu Model") && new_name_buf[0] != '\0' && new_path_buf[0] != '\0') {
            AiProfilesConfig updated = snap.ai_profiles;
            AiProfileEntry entry;
            entry.id = slugify_id(new_name_buf, "model");
            entry.name = new_name_buf;
            entry.kind = "gguf";
            entry.enabled = true;
            entry.model_path = new_path_buf;
            entry.args = new_args_buf;
            entry.show_console = new_show_console;
            updated.profiles.push_back(std::move(entry));
            state.enqueue("save_ai_profiles", nlohmann::json(updated), "save_ai_profiles");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Hủy")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // Popup: Add Script / .bat Extension
    if (ImGui::BeginPopupModal("Thêm Script Extension", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted("Gắn file .bat, .cmd, .ps1 hoặc .exe có sẵn (VD: start_ai.bat, pipeline.ps1)");
        ImGui::InputText("Tên Extension", new_name_buf, sizeof(new_name_buf));
        ImGui::InputText("File script", new_path_buf, sizeof(new_path_buf));
        ImGui::SameLine();
        if (ImGui::Button("Chọn file...")) {
            std::string p;
            if (browse_script_file(p)) strncpy_s(new_path_buf, p.c_str(), _TRUNCATE);
        }
        ImGui::InputText("Tham số (tùy chọn)", new_args_buf, sizeof(new_args_buf));
        ImGui::Checkbox("Hiện cửa sổ console", &new_show_console);
        if (ImGui::Button("Lưu Extension") && new_name_buf[0] != '\0' && new_path_buf[0] != '\0') {
            AiProfilesConfig updated = snap.ai_profiles;
            AiProfileEntry entry;
            entry.id = slugify_id(new_name_buf, "ext");
            entry.name = new_name_buf;
            entry.kind = "script";
            entry.enabled = true;
            entry.script_path = new_path_buf;
            entry.args = new_args_buf;
            entry.show_console = new_show_console;
            updated.extensions.push_back(std::move(entry));
            state.enqueue("save_ai_profiles", nlohmann::json(updated), "save_ai_profiles");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Hủy")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // Popup: AI Engine & Classifier Settings
    if (ImGui::BeginPopupModal("Cài đặt Local AI & Classifier", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(colors::Yellow, "Khuyến nghị: Chọn model 3B-8B chuyên gọi tool / JSON hơn là model chỉ chuyên code.");
        ImGui::Separator();
        ImGui::InputText("llama-server.exe", cfg_llama_buf, sizeof(cfg_llama_buf));
        ImGui::SameLine();
        if (ImGui::Button("Chọn exe...")) {
            std::string p;
            if (browse_exe_file(p)) strncpy_s(cfg_llama_buf, p.c_str(), _TRUNCATE);
        }
        ImGui::Checkbox("Bật AI Classifier on-demand (tự tắt sau khi phân loại)", &cfg_cls_enabled);
        ImGui::InputText("Classifier .gguf", cfg_cls_model_buf, sizeof(cfg_cls_model_buf));
        ImGui::SameLine();
        if (ImGui::Button("Chọn model...")) {
            std::string p;
            if (browse_gguf_file(p)) strncpy_s(cfg_cls_model_buf, p.c_str(), _TRUNCATE);
        }
        ImGui::InputInt("Cổng Classifier", &cfg_cls_port);
        ImGui::InputText("Cờ Classifier", cfg_cls_args_buf, sizeof(cfg_cls_args_buf));
        if (ImGui::Button("Lưu cấu hình")) {
            AiProfilesConfig updated = snap.ai_profiles;
            updated.llama_server_exe = cfg_llama_buf;
            updated.classifier.enabled = cfg_cls_enabled;
            updated.classifier.model_path = cfg_cls_model_buf;
            updated.classifier.port = std::clamp(cfg_cls_port, 1024, 65535);
            updated.classifier.extra_args = cfg_cls_args_buf;
            state.enqueue("save_ai_profiles", nlohmann::json(updated), "save_ai_profiles");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Hủy")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::EndChild();

    ImGui::SameLine();

    // Section 3: Power, Display & Elevated Task (Optional Services shown only if configured)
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
            ImGui::SameLine(120.0f);
            draw_badge(svc.state.c_str(), running ? colors::Green : colors::Gray);
            ImGui::SameLine(205.0f);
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
            launch_install_elevated_task(state);
        }
    }
    ImGui::EndChild();
}

} // namespace cl::ui
