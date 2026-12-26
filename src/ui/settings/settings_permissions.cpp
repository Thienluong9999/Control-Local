#include "ui/settings/settings_registry.hpp"

namespace cl::ui {

void render_settings_permissions(SettingsContext& ctx) {
    const float sc = ctx.sc;
    const auto& snap = ctx.snap;
    static bool uninstall_purge_data = false;

    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("QUYỀN CHẠY NỀN & GỠ CÀI ĐẶT");
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Quản lý tự khởi động, quyền Admin 1 lần (ETW FPS, quét MFT, xả Standby) và gỡ cài đặt.");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginChild("PermissionsCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Khởi động & Quyền hệ thống");
    ImGui::PopStyleColor();
    ImGui::Separator();

    bool autostart = snap.autostart_enabled;
    if (ImGui::Checkbox("Tự khởi động & chạy nền cùng Windows (~8 MB RAM, 0 MiB VRAM)", &autostart)) {
        ctx.state.enqueue("set_autostart", {{"enabled", autostart}}, "set_autostart");
    }
    ImGui::Spacing();

    ImGui::TextUnformatted("Tác vụ Admin 1 lần (ControlLocalElevated):");
    ImGui::SameLine();
    if (snap.elevated_task_installed) {
        draw_badge("[Đã cấp quyền Admin]", colors::Green);
    } else {
        draw_badge("[Chưa cài đặt]", colors::Yellow);
        ImGui::SameLine(0.0f, 12.0f * sc);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.44f, 0.10f, 1.0f));
        if (ImGui::SmallButton("Cấp quyền Admin (1 lần)")) {
            ctx.state.enqueue("install_elevated_task", nlohmann::json::object(), "install_elevated_task");
        }
        ImGui::PopStyleColor();
    }
    ImGui::TextDisabled("Chỉ dùng cho: đọc FPS qua Windows ETW (an toàn Anti-Cheat), quét MFT chỉ đọc và xả Standby.");
    ImGui::Spacing();

    if (ImGui::Button("Mở hộp thoại Thiết lập quyền")) {
        ctx.state.enqueue("open_permissions_dialog", nlohmann::json::object(), "open_permissions_dialog");
    }
    ImGui::EndChild();

    ImGui::Spacing();

    bool open_uninstall_modal = false;
    ImGui::BeginChild("UninstallCard", ImVec2(0.0f, 0.0f),
                      ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PushStyleColor(ImGuiCol_Text, colors::Red);
    ImGui::TextUnformatted("Gỡ cài đặt Control Local");
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::TextWrapped("Dừng dịch vụ nền, hủy tự khởi động, gỡ mục GPU Preferences do Control Local tạo và xóa tác vụ Admin tùy chọn.");
    ImGui::Spacing();

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.58f, 0.18f, 0.20f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.72f, 0.22f, 0.24f, 1.0f));
    if (ImGui::Button("Gỡ cài đặt...", ImVec2(140.0f * sc, 30.0f * sc))) {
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
            ctx.state.enqueue("uninstall_app", {{"purge_data", uninstall_purge_data}}, "uninstall_app");
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Hủy")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    ctx.slider_active = false;
}

} // namespace cl::ui
