#include "ui/ui_state.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

#include "common/win_utils.hpp"

namespace cl::ui {

namespace {

std::string format_size_mb(uint64_t bytes) {
    char buf[64]{};
    double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    if (mb >= 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.2f GB", mb / 1024.0);
    } else if (mb >= 1.0) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", mb);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(bytes) / 1024.0);
    }
    return buf;
}

std::string pick_folder_dialog() {
    BROWSEINFOW bi{};
    bi.lpszTitle = L"Chọn thư mục để quét hoặc tìm kiếm";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_NONEWFOLDERBUTTON;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return {};
    wchar_t path[MAX_PATH * 2]{};
    std::string out;
    if (SHGetPathFromIDListW(pidl, path)) {
        out = cl::win::wide_to_utf8(path);
    }
    CoTaskMemFree(pidl);
    return out;
}

ImVec4 candidate_risk_color(const StorageCandidate& c) {
    if (c.risk == "safe") return colors::Green;
    if (c.risk == "keep") return colors::Cyan;
    if (c.category == "search_hit") return colors::Cyan;
    return colors::Yellow;
}

const char* candidate_risk_label_vi(const StorageCandidate& c) {
    if (c.risk == "safe") return "An toàn";
    if (c.risk == "keep") return "Nên giữ";
    if (c.category == "search_hit") return "Kết quả tìm";
    return "Xem xét";
}

} // namespace

void render_panel_storage(UiState& state, const UiSnapshotData& snap) {
    static char search_buf[256] = "";
    static char root_buf[512] = "";
    static bool use_admin_mft = false;
    static bool confirm_permanent = false;
    static bool open_delete_modal = false;
    static float min_size_mb = 200.0f;
    static float min_dup_mb = 5.0f;
    static int view_mode = 0; // 0 = table, 1 = duplicate groups
    static std::unordered_set<std::string> selected_ids;
    static std::vector<std::string> modal_paths;
    static uint64_t modal_bytes = 0;
    static size_t modal_non_safe_count = 0;

    if (!snap.elevated_task_installed) {
        use_admin_mft = false;
    }

    const StorageScanStatus& st = snap.storage_status;
    bool busy = st.running;

    ImGui::PushStyleColor(ImGuiCol_Text, colors::Cyan);
    ImGui::TextUnformatted("Dọn rác, Tìm File nhanh & Quét sâu Admin (Chỉ đọc)");
    ImGui::PopStyleColor();
    ImGui::TextDisabled("Không ghi chỉ mục lên ổ cứng | RAM giới hạn | Xóa luôn do người dùng xác nhận (mặc định Thùng rác)");
    ImGui::Separator();

    ImGui::BeginChild("StorageSearchStrip", ImVec2(0.0f, 84.0f), ImGuiChildFlags_Borders);
    ImGui::SetNextItemWidth(320.0f);
    bool enter_search = ImGui::InputTextWithHint(
        "##StorageQuery",
        "Tìm: từ khóa, *.log, ext:tmp,log, >100MB, >30d",
        search_buf, sizeof(search_buf), ImGuiInputTextFlags_EnterReturnsTrue);

    ImGui::SameLine();
    ImGui::SetNextItemWidth(250.0f);
    ImGui::InputTextWithHint("##StorageRoot", "Ổ đĩa/Thư mục (trống = User + ổ cố định)", root_buf, sizeof(root_buf));

    ImGui::SameLine();
    if (ImGui::Button("Chọn...##BrowseRoot", ImVec2(72.0f, 0.0f))) {
        std::string picked = pick_folder_dialog();
        if (!picked.empty()) {
            std::strncpy(root_buf, picked.c_str(), sizeof(root_buf) - 1);
            root_buf[sizeof(root_buf) - 1] = '\0';
        }
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(busy);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.44f, 0.68f, 1.0f));
    if (ImGui::Button("Tìm kiếm", ImVec2(96.0f, 0.0f)) || (enter_search && !busy)) {
        StorageSearchRequest req;
        req.query = search_buf;
        req.root_path = root_buf;
        req.use_admin_mft = use_admin_mft && snap.elevated_task_installed;
        req.max_results = 200;
        selected_ids.clear();
        state.enqueue("storage_search", req, "storage_search");
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();

    ImGui::BeginDisabled(!snap.elevated_task_installed);
    ImGui::Checkbox("Quét sâu Admin (MFT - chỉ đọc)", &use_admin_mft);
    ImGui::EndDisabled();
    if (!snap.elevated_task_installed) {
        ImGui::SameLine();
        ImGui::TextDisabled("(Chưa cài Admin Task)");
    }
    ImGui::SameLine();
    ImGui::TextDisabled("  |  File lớn >= ");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70.0f);
    ImGui::DragFloat("##MinSizeMb", &min_size_mb, 5.0f, 1.0f, 50000.0f, "%.0f MB");
    ImGui::SameLine();
    ImGui::TextDisabled("  Trùng >= ");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(65.0f);
    ImGui::DragFloat("##MinDupMb", &min_dup_mb, 1.0f, 0.1f, 5000.0f, "%.1f MB");
    ImGui::EndChild();

    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Quét rác nhanh", ImVec2(128.0f, 28.0f))) {
        StorageScanRequest req;
        req.mode = "quick_junk";
        req.stale_days = 30;
        selected_ids.clear();
        view_mode = 0;
        state.enqueue("storage_scan_start", req, "storage_scan_start");
    }
    ImGui::SameLine();
    if (ImGui::Button("File lớn", ImVec2(92.0f, 28.0f))) {
        StorageScanRequest req;
        req.mode = "large_files";
        req.root_path = root_buf;
        req.min_size_mb = min_size_mb;
        selected_ids.clear();
        view_mode = 0;
        state.enqueue("storage_scan_start", req, "storage_scan_start");
    }
    ImGui::SameLine();
    if (ImGui::Button("Tìm trùng lặp SHA-256", ImVec2(168.0f, 28.0f))) {
        StorageScanRequest req;
        req.mode = "duplicates";
        req.root_path = root_buf;
        req.min_dup_mb = min_dup_mb;
        selected_ids.clear();
        view_mode = 1;
        state.enqueue("storage_scan_start", req, "storage_scan_start");
    }
    ImGui::SameLine();
    if (ImGui::Button("Quét thư mục...", ImVec2(124.0f, 28.0f))) {
        std::string picked = (root_buf[0] != '\0') ? std::string(root_buf) : pick_folder_dialog();
        if (!picked.empty()) {
            std::strncpy(root_buf, picked.c_str(), sizeof(root_buf) - 1);
            root_buf[sizeof(root_buf) - 1] = '\0';
            StorageScanRequest req;
            req.mode = "custom_folder";
            req.root_path = picked;
            req.min_size_mb = 1.0;
            selected_ids.clear();
            view_mode = 0;
            state.enqueue("storage_scan_start", req, "storage_scan_start");
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!snap.elevated_task_installed);
    if (ImGui::Button("Quét sâu Admin", ImVec2(128.0f, 28.0f))) {
        StorageScanRequest req;
        req.mode = "admin_deep_scan";
        req.root_path = root_buf;
        if (std::strlen(root_buf) >= 2 && root_buf[1] == ':') {
            req.drive = std::string(root_buf, 2);
        } else {
            req.drive = "C:";
        }
        req.min_size_mb = min_size_mb;
        selected_ids.clear();
        view_mode = 0;
        state.enqueue("storage_scan_start", req, "storage_scan_start");
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(!busy);
    if (ImGui::Button("Hủy", ImVec2(64.0f, 28.0f))) {
        state.enqueue("storage_scan_cancel", nlohmann::json::object(), "storage_scan_cancel");
    }
    ImGui::EndDisabled();

    if (st.running) {
        draw_badge("[ĐANG QUÉT...]", colors::Cyan);
    } else if (st.cancelled) {
        draw_badge("[ĐÃ HỦY]", colors::Orange);
    } else if (st.ai_busy) {
        draw_badge("[AI ĐANG PHÂN TÍCH...]", colors::Purple);
    } else {
        draw_badge("[SẴN SÀNG]", colors::Green);
    }
    ImGui::SameLine();
    ImGui::Text("%s | %llu file, %llu thư mục | %s | %llu ms%s",
                st.status_message.c_str(),
                static_cast<unsigned long long>(st.files_scanned),
                static_cast<unsigned long long>(st.dirs_scanned),
                format_size_mb(st.total_reclaimable_bytes).c_str(),
                static_cast<unsigned long long>(st.elapsed_ms),
                st.used_admin_mft ? " | MFT Admin" : "");

    size_t sel_count = 0;
    uint64_t sel_bytes = 0;
    for (const auto& c : st.candidates) {
        if (selected_ids.count(c.id)) {
            ++sel_count;
            sel_bytes += c.size_bytes;
        }
    }

    ImGui::BeginDisabled(st.candidates.empty() || st.ai_busy || busy);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.38f, 0.24f, 0.62f, 1.0f));
    if (ImGui::Button("Phân tích mục lạ bằng AI", ImVec2(198.0f, 26.0f))) {
        state.enqueue("storage_ai_analyze", nlohmann::json::object(), "storage_ai_analyze");
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Button("Chọn mục An toàn", ImVec2(142.0f, 26.0f))) {
        selected_ids.clear();
        for (const auto& c : st.candidates) {
            if (c.risk == "safe") selected_ids.insert(c.id);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Bỏ chọn", ImVec2(76.0f, 26.0f))) {
        selected_ids.clear();
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(sel_count == 0);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.20f, 0.22f, 1.0f));
    std::string del_btn = "Xóa mục đã chọn (" + std::to_string(sel_count) + " | " + format_size_mb(sel_bytes) + ")";
    if (ImGui::Button(del_btn.c_str(), ImVec2(248.0f, 26.0f))) {
        modal_paths.clear();
        modal_bytes = 0;
        modal_non_safe_count = 0;
        for (const auto& c : st.candidates) {
            if (selected_ids.count(c.id)) {
                modal_paths.push_back(c.path);
                modal_bytes += c.size_bytes;
                if (c.risk != "safe") ++modal_non_safe_count;
            }
        }
        confirm_permanent = false;
        open_delete_modal = true;
    }
    ImGui::PopStyleColor();
    ImGui::EndDisabled();

    if (!st.duplicates.empty()) {
        ImGui::SameLine();
        if (ImGui::RadioButton("Bảng kết quả", view_mode == 0)) view_mode = 0;
        ImGui::SameLine();
        if (ImGui::RadioButton("Nhóm trùng lặp", view_mode == 1)) view_mode = 1;
    }

    ImGui::Separator();

    if (view_mode == 1 && !st.duplicates.empty()) {
        ImGui::BeginChild("DupGroupsView", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
        for (size_t gi = 0; gi < st.duplicates.size(); ++gi) {
            const auto& g = st.duplicates[gi];
            uint64_t waste = g.file_size_bytes * (g.paths.size() > 1 ? (g.paths.size() - 1) : 0);
            std::string hdr = "#" + std::to_string(gi + 1) + "  SHA-256: " + g.sha256_short +
                              "  |  " + std::to_string(g.paths.size()) + " bản  |  " +
                              format_size_mb(g.file_size_bytes) + "/file (tiết kiệm ~" +
                              format_size_mb(waste) + ")";
            if (ImGui::CollapsingHeader(hdr.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                for (size_t pi = 0; pi < g.paths.size(); ++pi) {
                    const std::string& p = g.paths[pi];
                    std::string id_key;
                    for (const auto& c : st.candidates) {
                        if (c.path == p) { id_key = c.id; break; }
                    }
                    if (id_key.empty()) id_key = p;
                    bool chk = selected_ids.count(id_key) > 0;
                    if (ImGui::Checkbox(("##dup_" + std::to_string(gi) + "_" + std::to_string(pi)).c_str(), &chk)) {
                        if (chk) selected_ids.insert(id_key);
                        else selected_ids.erase(id_key);
                    }
                    ImGui::SameLine();
                    if (pi == 0) draw_badge("[Giữ]", colors::Cyan);
                    else draw_badge("[Trùng]", colors::Yellow);
                    ImGui::SameLine();
                    ImGui::TextUnformatted(p.c_str());
                    ImGui::SameLine();
                    if (ImGui::SmallButton(("Mở##dm_" + std::to_string(gi) + "_" + std::to_string(pi)).c_str())) {
                        state.enqueue_action("storage", "open_in_explorer", p, {{"path", p}}, "Open duplicate in Explorer");
                    }
                }
            }
        }
        ImGui::EndChild();
    } else {
        constexpr ImGuiTableFlags tflags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                           ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY |
                                           ImGuiTableFlags_SizingStretchProp;
        if (ImGui::BeginTable("StorageResultsTable", 8, tflags, ImVec2(0.0f, 0.0f))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Chọn", ImGuiTableColumnFlags_WidthFixed, 44.0f);
            ImGui::TableSetupColumn("Mức độ", ImGuiTableColumnFlags_WidthFixed, 92.0f);
            ImGui::TableSetupColumn("Loại", ImGuiTableColumnFlags_WidthFixed, 96.0f);
            ImGui::TableSetupColumn("Đường dẫn", ImGuiTableColumnFlags_WidthStretch, 2.5f);
            ImGui::TableSetupColumn("Dung lượng", ImGuiTableColumnFlags_WidthFixed, 86.0f);
            ImGui::TableSetupColumn("Tuổi", ImGuiTableColumnFlags_WidthFixed, 54.0f);
            ImGui::TableSetupColumn("Mô tả / Gợi ý", ImGuiTableColumnFlags_WidthStretch, 1.4f);
            ImGui::TableSetupColumn("Thao tác", ImGuiTableColumnFlags_WidthFixed, 86.0f);
            ImGui::TableHeadersRow();

            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(st.candidates.size()));
            while (clipper.Step()) {
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                    const auto& c = st.candidates[static_cast<size_t>(row)];
                    ImGui::PushID(c.id.c_str());
                    ImGui::TableNextRow();

                    ImGui::TableSetColumnIndex(0);
                    bool chk = selected_ids.count(c.id) > 0;
                    if (ImGui::Checkbox("##sel", &chk)) {
                        if (chk) selected_ids.insert(c.id);
                        else selected_ids.erase(c.id);
                    }

                    ImGui::TableSetColumnIndex(1);
                    draw_badge(candidate_risk_label_vi(c), candidate_risk_color(c));

                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextUnformatted(c.category.c_str());

                    ImGui::TableSetColumnIndex(3);
                    ImGui::TextUnformatted(c.path.c_str());
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s", c.path.c_str());
                    }

                    ImGui::TableSetColumnIndex(4);
                    ImGui::TextUnformatted(format_size_mb(c.size_bytes).c_str());

                    ImGui::TableSetColumnIndex(5);
                    ImGui::Text("%dd", c.age_days);

                    ImGui::TableSetColumnIndex(6);
                    if (!c.ai_reason.empty()) {
                        ImGui::TextUnformatted(c.ai_reason.c_str());
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("%s (conf=%.2f)", c.ai_reason.c_str(), c.ai_confidence);
                        }
                    } else if (!c.group_label.empty()) {
                        ImGui::TextDisabled("%s", c.group_label.c_str());
                    } else {
                        ImGui::TextDisabled("-");
                    }

                    ImGui::TableSetColumnIndex(7);
                    if (ImGui::SmallButton("Mở thư mục")) {
                        state.enqueue_action("storage", "open_in_explorer", c.path, {{"path", c.path}}, "Open in Explorer");
                    }

                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
        }
    }

    if (open_delete_modal) {
        ImGui::OpenPopup("Xác nhận xóa mục đã chọn");
        open_delete_modal = false;
    }

    if (ImGui::BeginPopupModal("Xác nhận xóa mục đã chọn", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Bạn đã chọn %zu mục (tổng ~%s).", modal_paths.size(), format_size_mb(modal_bytes).c_str());
        if (modal_non_safe_count > 0) {
            ImGui::PushStyleColor(ImGuiCol_Text, colors::Yellow);
            ImGui::Text("Lưu ý: có %zu mục mức Xem xét/Nên giữ — hãy kiểm tra kỹ đường dẫn trước khi xóa.",
                        modal_non_safe_count);
            ImGui::PopStyleColor();
        }
        ImGui::TextDisabled("Mọi đường dẫn vẫn được SafetyGuard kiểm tra lại trước khi xóa.");
        ImGui::Separator();

        int preview_n = static_cast<int>(std::min<size_t>(6, modal_paths.size()));
        for (int i = 0; i < preview_n; ++i) {
            ImGui::BulletText("%s", modal_paths[static_cast<size_t>(i)].c_str());
        }
        if (modal_paths.size() > 6) {
            ImGui::TextDisabled("... và %zu mục khác", modal_paths.size() - 6);
        }

        ImGui::Separator();
        ImGui::Spacing();

        // Default safe action: Recycle Bin
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.14f, 0.48f, 0.30f, 1.0f));
        if (ImGui::Button("Chuyển vào Thùng rác (An toàn)", ImVec2(248.0f, 32.0f))) {
            nlohmann::json params = {
                {"paths", modal_paths},
                {"permanent", false},
                {"confirm_permanent", false}
            };
            state.enqueue_action("storage", "delete_paths", "", params, "User confirmed Recycle Bin delete");
            selected_ids.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();

        ImGui::SameLine();
        if (ImGui::Button("Hủy bỏ", ImVec2(90.0f, 32.0f))) {
            confirm_permanent = false;
            ImGui::CloseCurrentPopup();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_Text, colors::Red);
        ImGui::Checkbox("Xóa vĩnh viễn (không qua Thùng rác - không thể khôi phục)", &confirm_permanent);
        ImGui::PopStyleColor();

        ImGui::BeginDisabled(!confirm_permanent);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.16f, 0.16f, 1.0f));
        if (ImGui::Button("Xóa vĩnh viễn ngay", ImVec2(200.0f, 30.0f))) {
            nlohmann::json params = {
                {"paths", modal_paths},
                {"permanent", true},
                {"confirm_permanent", true}
            };
            state.enqueue_action("storage", "delete_paths", "", params, "User explicitly confirmed permanent delete");
            selected_ids.clear();
            confirm_permanent = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::EndDisabled();

        ImGui::EndPopup();
    }
}

} // namespace cl::ui
