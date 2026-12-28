#include "ui/panels/local_ai_modals.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <unordered_set>

#include "common/win_utils.hpp"

namespace cl::ui {

namespace {

constexpr const char* kDefaultToolArgs =
    "--host 127.0.0.1 --port 8080 -ngl 99 -c 16384 -ctk q4_0 -ctv q4_0 -fa on --jinja --temp 0.3";
constexpr const char* kDefaultChatArgs =
    "--host 127.0.0.1 --port 8080 -ngl 99 -c 32768 -ctk q4_0 -ctv q4_0 -fa on --jinja --context-shift --temp 0.7";
constexpr const char* kDefaultLowVramArgs =
    "--host 127.0.0.1 --port 8080 -ngl 99 -cmoe -c 16384 -ctk q4_0 -ctv q4_0 -fa on --jinja";

bool browse_file_open(std::string& out_path, const wchar_t* filter) {
    wchar_t buf[MAX_PATH * 2]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        out_path = win::wide_to_utf8(buf);
        return true;
    }
    return false;
}

bool browse_file_save(std::string& out_path, const wchar_t* filter, const wchar_t* default_name, const wchar_t* def_ext) {
    wchar_t buf[MAX_PATH * 2]{};
    if (default_name) {
        wcsncpy_s(buf, default_name, _TRUNCATE);
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
    ofn.lpstrDefExt = def_ext;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn)) {
        out_path = win::wide_to_utf8(buf);
        return true;
    }
    return false;
}

bool is_reparse_point(const std::filesystem::path& p) {
    DWORD attrs = GetFileAttributesW(p.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

bool path_exists_utf8(const std::string& p) {
    std::string trimmed = trim_ascii_ws(p);
    if (trimmed.empty()) return false;
    std::error_code ec;
    return std::filesystem::is_regular_file(std::filesystem::path(win::utf8_to_wide(trimmed)), ec) && !ec;
}

std::string sanitize_filename(std::string s) {
    for (char& c : s) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u < 32 || c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*') {
            c = '_';
        }
    }
    s = trim_ascii_ws(s);
    while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();
    return s.empty() ? "ai_profile" : s;
}

std::string find_on_path_utf8(const wchar_t* exe_name) {
    wchar_t found[MAX_PATH * 2]{};
    DWORD n = SearchPathW(nullptr, exe_name, nullptr, static_cast<DWORD>(std::size(found)), found, nullptr);
    if (n > 0 && n < std::size(found)) {
        return win::wide_to_utf8(found);
    }
    return {};
}

std::string find_ollama_exe_utf8() {
    std::string on_path = find_on_path_utf8(L"ollama.exe");
    if (!on_path.empty()) return on_path;
    wchar_t local_app[MAX_PATH * 2]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, static_cast<DWORD>(std::size(local_app)));
    if (n > 0 && n < std::size(local_app)) {
        std::filesystem::path p = std::filesystem::path(local_app) / L"Programs" / L"Ollama" / L"ollama.exe";
        std::error_code ec;
        if (std::filesystem::is_regular_file(p, ec) && !ec) {
            return win::wide_to_utf8(p.wstring());
        }
    }
    return {};
}

std::string join_csv(const std::vector<std::string>& items) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].empty()) continue;
        if (!out.empty()) out += ", ";
        out += items[i];
    }
    return out;
}

std::vector<std::string> split_csv(const char* raw) {
    std::vector<std::string> out;
    if (!raw) return out;
    std::stringstream ss(raw);
    std::string tok;
    while (std::getline(ss, tok, ',')) {
        size_t a = tok.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) continue;
        size_t b = tok.find_last_not_of(" \t\r\n");
        std::string trimmed = tok.substr(a, b - a + 1);
        if (!trimmed.empty()) out.push_back(std::move(trimmed));
    }
    return out;
}

float ui_scale_factor() {
    return (std::max)(1.0f, ImGui::GetFontSize() / 16.5f);
}

bool has_flag_token(std::string_view args, std::string_view tok) {
    auto is_ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    size_t pos = 0;
    while ((pos = args.find(tok, pos)) != std::string_view::npos) {
        const bool left_ok = (pos == 0) || is_ws(args[pos - 1]);
        const size_t end = pos + tok.size();
        const bool right_ok = (end == args.size()) || is_ws(args[end]) || args[end] == '=';
        if (left_ok && right_ok) return true;
        pos = end;
    }
    return false;
}

void append_flag_if_missing(char* buf, size_t buf_sz, const char* flag, const char* check_tok) {
    std::string cur(buf);
    if (has_flag_token(cur, check_tok)) return;
    const bool need_space = !cur.empty() && cur.back() != ' ' && cur.back() != '\t' && cur.back() != '\n' && cur.back() != '\r';
    const size_t add_len = (need_space ? 1u : 0u) + std::strlen(flag);
    if (cur.size() + add_len >= buf_sz) return;
    if (need_space) cur.push_back(' ');
    cur += flag;
    strncpy_s(buf, buf_sz, cur.c_str(), _TRUNCATE);
}

std::string pretty_stem(const std::filesystem::path& p) {
    std::string name = win::wide_to_utf8(p.stem().wstring());
    // Strip trailing -00001-of-MMMMM only when non-empty prefix remains and MMMMM >= 2
    if (name.size() > 15) {
        const size_t n = name.size();
        int total = 0;
        bool digits_ok = true;
        for (size_t i = n - 5; i < n; ++i) {
            if (name[i] < '0' || name[i] > '9') {
                digits_ok = false;
                break;
            }
            total = total * 10 + (name[i] - '0');
        }
        if (digits_ok && total >= 2) {
            std::string low = win::to_lower_ascii(name.substr(n - 15, 10));
            if (low == "-00001-of-") {
                name.resize(n - 15);
            }
        }
    }
    return name;
}

size_t find_entry_index_by_id(const std::vector<AiProfileEntry>& vec, const std::string& id, size_t fallback_index) {
    if (!id.empty()) {
        for (size_t i = 0; i < vec.size(); ++i) {
            if (vec[i].id == id) return i;
        }
        return vec.size();
    }
    return (fallback_index < vec.size()) ? fallback_index : vec.size();
}

void run_discovery_scan(AiDiscoveryState& disc, const AiProfilesConfig& cfg) {
    disc.items.clear();
    disc.scanned = true;
    disc.summary.clear();

    std::unordered_set<std::string> existing_paths;
    const std::string cfg_llama_trimmed = trim_ascii_ws(cfg.llama_server_exe);
    if (!cfg_llama_trimmed.empty()) existing_paths.insert(win::canonical_path(cfg_llama_trimmed));
    for (const auto& p : cfg.profiles) {
        if (!p.model_path.empty()) existing_paths.insert(win::canonical_path(p.model_path));
        if (!p.script_path.empty()) existing_paths.insert(win::canonical_path(p.script_path));
    }
    for (const auto& e : cfg.extensions) {
        if (!e.script_path.empty()) existing_paths.insert(win::canonical_path(e.script_path));
        if (!e.model_path.empty()) existing_paths.insert(win::canonical_path(e.model_path));
    }

    const bool has_valid_engine = path_exists_utf8(cfg.llama_server_exe);
    auto add_item = [&](const std::string& label, const std::string& kind, const std::string& path, const std::string& args) {
        std::string canon = win::canonical_path(path);
        for (const auto& it : disc.items) {
            if (win::canonical_path(it.path) == canon && it.kind == kind) return;
        }
        bool added = existing_paths.count(canon) > 0;
        bool auto_select = !added && !(kind == "engine" && has_valid_engine);
        disc.items.push_back({label, kind, path, args, added, auto_select});
    };

    if (std::string llama = find_on_path_utf8(L"llama-server.exe"); !llama.empty()) {
        add_item("llama-server.exe (PATH)", "engine", llama, "");
    }
    if (std::string ollama = find_ollama_exe_utf8(); !ollama.empty()) {
        add_item("Ollama (serve)", "script", ollama, "serve");
    }

    const std::string scan_dir_trimmed = trim_ascii_ws(disc.scan_dir);
    if (!scan_dir_trimmed.empty()) {
        std::filesystem::path root(win::utf8_to_wide(scan_dir_trimmed));
        std::error_code ec;
        if (std::filesystem::is_directory(root, ec) && !ec && !is_reparse_point(root)) {
            auto scan_dir_depth = [&](auto&& self, const std::filesystem::path& dir, int depth) -> void {
                if (depth > 2) return;
                std::error_code iter_ec;
                std::filesystem::directory_iterator it(dir, std::filesystem::directory_options::skip_permission_denied, iter_ec);
                if (iter_ec) return;
                for (; it != std::filesystem::directory_iterator(); it.increment(iter_ec)) {
                    if (iter_ec) {
                        iter_ec.clear();
                        continue;
                    }
                    const auto& entry = *it;
                    const auto& ep = entry.path();
                    if (is_reparse_point(ep)) continue;
                    std::error_code stat_ec;
                    if (entry.is_directory(stat_ec) && !stat_ec) {
                        std::string dname = win::to_lower_ascii(win::wide_to_utf8(ep.filename().wstring()));
                        if (dname == ".git" || dname == "node_modules" || dname == "__pycache__") continue;
                        self(self, ep, depth + 1);
                        continue;
                    }
                    stat_ec.clear();
                    if (!entry.is_regular_file(stat_ec) || stat_ec) continue;
                    std::string fname = win::wide_to_utf8(ep.filename().wstring());
                    std::string fname_low = win::to_lower_ascii(fname);
                    std::string ext = win::to_lower_ascii(win::wide_to_utf8(ep.extension().wstring()));
                    std::string full_utf8 = win::wide_to_utf8(ep.wstring());
                    if (fname_low == "llama-server.exe") {
                        add_item("llama-server.exe", "engine", full_utf8, "");
                    } else if (ext == ".gguf") {
                        if (is_secondary_gguf_shard(fname)) continue;
                        add_item(pretty_stem(ep), "gguf", full_utf8, kDefaultToolArgs);
                    } else if (ext == ".bat" || ext == ".cmd" || ext == ".ps1") {
                        add_item(fname, "script", full_utf8, "");
                    }
                }
            };
            scan_dir_depth(scan_dir_depth, root, 0);
        } else {
            disc.summary = "Thư mục không hợp lệ hoặc là liên kết (reparse point).";
            return;
        }
    }

    if (disc.items.empty()) {
        disc.summary = "Không tìm thấy llama-server.exe, Ollama, model .gguf hoặc script nào.";
    } else {
        disc.summary = "Tìm thấy " + std::to_string(disc.items.size()) + " mục (đã bỏ chọn các mục đã gắn).";
    }
}

void fill_editor_from_entry(ProfileEditorState& ed, const AiProfileEntry& entry) {
    ed.kind = (entry.kind == "script") ? "script" : "gguf";
    strncpy_s(ed.name, entry.name.c_str(), _TRUNCATE);
    const std::string& target_path = (ed.kind == "script") ? entry.script_path : entry.model_path;
    strncpy_s(ed.path, target_path.c_str(), _TRUNCATE);
    strncpy_s(ed.args, entry.args.c_str(), _TRUNCATE);
    strncpy_s(ed.working_dir, entry.working_dir.c_str(), _TRUNCATE);
    strncpy_s(ed.stop_procs, join_csv(entry.stop_processes).c_str(), _TRUNCATE);
    ed.show_console = entry.show_console;
    ed.enabled = entry.enabled;
    ed.cleanup_dirs = entry.cleanup_dirs;
    ed.companions.clear();
    for (const auto& c : entry.companions) {
        CompanionDraft cd;
        strncpy_s(cd.name, c.name.c_str(), _TRUNCATE);
        strncpy_s(cd.exe_path, c.exe_path.c_str(), _TRUNCATE);
        strncpy_s(cd.model_path, c.model_path.c_str(), _TRUNCATE);
        strncpy_s(cd.args, c.args.c_str(), _TRUNCATE);
        cd.show_console = c.show_console;
        ed.companions.push_back(cd);
    }
    ed.status_error.clear();
}

} // namespace

std::string pick_folder_dialog_win(const wchar_t* title) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool need_uninit = (hr == S_OK || hr == S_FALSE);
    BROWSEINFOW bi{};
    bi.hwndOwner = GetActiveWindow();
    bi.lpszTitle = title ? title : L"Chọn thư mục";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NONEWFOLDERBUTTON;
    if (SUCCEEDED(hr)) {
        bi.ulFlags |= BIF_NEWDIALOGSTYLE;
    }
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    std::string out;
    if (pidl) {
        wchar_t path[MAX_PATH * 2]{};
        if (SHGetPathFromIDListW(pidl, path)) {
            out = win::wide_to_utf8(path);
        }
        CoTaskMemFree(pidl);
    }
    if (need_uninit) {
        CoUninitialize();
    }
    return out;
}

bool browse_exe_file(std::string& out_path) {
    return browse_file_open(out_path, L"Executables (*.exe)\0*.exe\0All Files (*.*)\0*.*\0");
}

bool browse_gguf_file(std::string& out_path) {
    return browse_file_open(out_path, L"GGUF Models (*.gguf)\0*.gguf\0All Files (*.*)\0*.*\0");
}

bool browse_script_file(std::string& out_path) {
    return browse_file_open(out_path, L"Scripts & Launchers (*.bat;*.cmd;*.ps1;*.exe)\0*.bat;*.cmd;*.ps1;*.exe\0All Files (*.*)\0*.*\0");
}

std::string slugify_ai_id(const std::string& name, const char* prefix, const AiProfilesConfig& cfg) {
    std::string out;
    for (unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out.push_back(static_cast<char>(c));
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (c == ' ' || c == '-' || c == '_') out.push_back('_');
    }
    if (out.empty()) out = win::generate_id(prefix);

    auto id_exists = [&](const std::string& candidate) {
        for (const auto& p : cfg.profiles) {
            if (p.id == candidate) return true;
        }
        for (const auto& e : cfg.extensions) {
            if (e.id == candidate) return true;
        }
        return false;
    };

    if (!id_exists(out)) return out;
    for (int suffix = 2; suffix < 1000; ++suffix) {
        std::string candidate = out + "-" + std::to_string(suffix);
        if (!id_exists(candidate)) return candidate;
    }
    return win::generate_id(prefix);
}

bool ai_entry_file_ok(const AiProfileEntry& entry, const AiProfilesConfig& cfg, std::string* out_reason) {
    if (entry.kind == "script") {
        if (!path_exists_utf8(entry.script_path)) {
            if (out_reason) *out_reason = "Thiếu file script: " + entry.script_path;
            return false;
        }
        return true;
    }
    if (!path_exists_utf8(cfg.llama_server_exe)) {
        if (out_reason) *out_reason = "Chưa cấu hình hoặc thiếu llama-server.exe";
        return false;
    }
    if (!path_exists_utf8(entry.model_path)) {
        if (out_reason) *out_reason = "Thiếu file model .gguf: " + entry.model_path;
        return false;
    }
    return true;
}

void begin_add_profile(ProfileEditorState& ed, const std::string& kind) {
    ed = ProfileEditorState{};
    ed.open_req = true;
    ed.kind = (kind == "script") ? "script" : "gguf";
    ed.show_console = (ed.kind == "script");
    ed.enabled = true;
    strncpy_s(ed.stop_procs, "llama-server.exe, litellm.exe", _TRUNCATE);
    if (ed.kind == "gguf") {
        strncpy_s(ed.args, kDefaultToolArgs, _TRUNCATE);
    }
}

void begin_edit_profile(ProfileEditorState& ed, const AiProfileEntry& entry, bool is_ext, size_t fallback_index) {
    ed = ProfileEditorState{};
    ed.open_req = true;
    ed.is_edit = true;
    ed.edit_is_ext = is_ext;
    ed.edit_id = entry.id;
    ed.edit_fallback_index = fallback_index;
    fill_editor_from_entry(ed, entry);
}

void begin_clone_profile(ProfileEditorState& ed, const AiProfileEntry& entry, const AiProfilesConfig& /*cfg*/) {
    ed = ProfileEditorState{};
    ed.open_req = true;
    fill_editor_from_entry(ed, entry);
    std::string base_name = entry.name.empty() ? entry.id : entry.name;
    std::string copy_name = base_name + " (Copy)";
    strncpy_s(ed.name, copy_name.c_str(), _TRUNCATE);
}

void begin_ai_discovery(AiDiscoveryState& disc, const AiProfilesConfig& cfg) {
    disc.open_req = true;
    const std::string llama_trimmed = trim_ascii_ws(cfg.llama_server_exe);
    if (!has_non_ws(disc.scan_dir) && !llama_trimmed.empty()) {
        std::filesystem::path p(win::utf8_to_wide(llama_trimmed));
        std::filesystem::path parent_p = p.parent_path();
        if (!parent_p.empty() && parent_p != p.root_path()) {
            std::string parent = win::wide_to_utf8(parent_p.wstring());
            strncpy_s(disc.scan_dir, parent.c_str(), _TRUNCATE);
        }
    }
    run_discovery_scan(disc, cfg);
}

void begin_classifier_settings(ClassifierModalState& st, const AiProfilesConfig& cfg) {
    st = ClassifierModalState{};
    st.open_req = true;
    strncpy_s(st.llama_exe, cfg.llama_server_exe.c_str(), _TRUNCATE);
    strncpy_s(st.model_path, cfg.classifier.model_path.c_str(), _TRUNCATE);
    strncpy_s(st.extra_args, cfg.classifier.extra_args.c_str(), _TRUNCATE);
    st.port = (cfg.classifier.port >= 1024 && cfg.classifier.port <= 65535) ? cfg.classifier.port : 8089;
    st.enabled = cfg.classifier.enabled;
}

void render_profile_editor_modal(UiState& state, const UiSnapshotData& snap, ProfileEditorState& ed) {
    constexpr const char* kModalTitle = "Cấu hình Model / Extension";
    if (ed.open_req) {
        ImGui::OpenPopup(kModalTitle);
        ed.open_req = false;
    }

    const float sc = ui_scale_factor();
    ImGui::SetNextWindowSizeConstraints(ImVec2(640.0f * sc, 360.0f * sc), ImVec2(920.0f * sc, 760.0f * sc));
    if (!ImGui::BeginPopupModal(kModalTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    ImGui::TextColored(colors::Cyan, ed.is_edit ? "Chỉnh sửa cấu hình Local AI" : "Thêm mới Model / Script Extension");
    ImGui::Separator();

    int kind_idx = (ed.kind == "script") ? 1 : 0;
    ImGui::BeginDisabled(ed.is_edit);
    if (ImGui::RadioButton("Model GGUF (llama-server)", kind_idx == 0)) ed.kind = "gguf";
    ImGui::SameLine();
    if (ImGui::RadioButton("Script / .bat / .cmd / .ps1 / .exe", kind_idx == 1)) ed.kind = "script";
    ImGui::EndDisabled();

    ImGui::InputText("Tên hiển thị", ed.name, sizeof(ed.name));
    ImGui::Checkbox("Bật (cho phép chạy)", &ed.enabled);
    ImGui::SameLine();
    ImGui::Checkbox("Hiện cửa sổ console", &ed.show_console);

    ImGui::InputText(ed.kind == "script" ? "File script / exe" : "File model (.gguf)", ed.path, sizeof(ed.path));
    ImGui::SameLine();
    if (ImGui::Button("Chọn file...##EdPath")) {
        std::string picked;
        bool ok = (ed.kind == "script") ? browse_script_file(picked) : browse_gguf_file(picked);
        if (ok) strncpy_s(ed.path, picked.c_str(), _TRUNCATE);
    }

    if (ed.path[0] != '\0' && !path_exists_utf8(ed.path)) {
        ImGui::TextColored(colors::Red, "Cảnh báo: Không tìm thấy file trên ổ đĩa.");
    }
    if (ed.kind == "gguf" && !path_exists_utf8(snap.ai_profiles.llama_server_exe)) {
        ImGui::TextColored(colors::Yellow, "Lưu ý: Chưa cấu hình hoặc thiếu llama-server.exe (mở 'Cài đặt AI').");
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Preset nhanh:");
    ImGui::SameLine();
    ImGui::BeginDisabled(ed.is_edit && ed.kind != "gguf");
    if (ImGui::SmallButton("Tool-Calling 16K")) {
        if (!ed.is_edit) ed.kind = "gguf";
        strncpy_s(ed.args, kDefaultToolArgs, _TRUNCATE);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Chat/Coding 32K")) {
        if (!ed.is_edit) ed.kind = "gguf";
        strncpy_s(ed.args, kDefaultChatArgs, _TRUNCATE);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Low-VRAM MoE")) {
        if (!ed.is_edit) ed.kind = "gguf";
        strncpy_s(ed.args, kDefaultLowVramArgs, _TRUNCATE);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(ed.is_edit && ed.kind != "script");
    if (ImGui::SmallButton("Ollama Serve")) {
        if (!ed.is_edit) ed.kind = "script";
        std::string ollama = find_ollama_exe_utf8();
        if (!ollama.empty()) strncpy_s(ed.path, ollama.c_str(), _TRUNCATE);
        if (ed.name[0] == '\0') strncpy_s(ed.name, "Ollama Server", _TRUNCATE);
        if (ed.stop_procs[0] == '\0' || std::strcmp(ed.stop_procs, "llama-server.exe, litellm.exe") == 0) {
            strncpy_s(ed.stop_procs, "ollama.exe, ollama_llama_server.exe", _TRUNCATE);
        }
        strncpy_s(ed.args, "serve", _TRUNCATE);
        ed.show_console = true;
    }
    ImGui::EndDisabled();

    int detected_port = parse_port_from_args(ed.args);
    if (detected_port > 0) {
        ImGui::Text("Cờ lệnh / tham số (cổng phát hiện: :%d | %zu/2047 byte):", detected_port, std::strlen(ed.args));
    } else {
        ImGui::Text("Cờ lệnh / tham số (%zu/2047 byte):", std::strlen(ed.args));
    }
    ImGui::InputTextMultiline("##EdArgs", ed.args, sizeof(ed.args), ImVec2(680.0f * sc, 76.0f * sc));

    if (ed.kind == "gguf") {
        ImGui::TextDisabled("Chèn nhanh:");
        ImGui::SameLine();
        if (ImGui::SmallButton("-ngl 99")) append_flag_if_missing(ed.args, sizeof(ed.args), "-ngl 99", "-ngl");
        ImGui::SameLine();
        if (ImGui::SmallButton("-fa on")) append_flag_if_missing(ed.args, sizeof(ed.args), "-fa on", "-fa");
        ImGui::SameLine();
        if (ImGui::SmallButton("--jinja")) append_flag_if_missing(ed.args, sizeof(ed.args), "--jinja", "--jinja");
        ImGui::SameLine();
        if (ImGui::SmallButton("KV q4_0")) append_flag_if_missing(ed.args, sizeof(ed.args), "-ctk q4_0 -ctv q4_0", "-ctk");
        ImGui::SameLine();
        if (ImGui::SmallButton("--context-shift")) append_flag_if_missing(ed.args, sizeof(ed.args), "--context-shift", "--context-shift");
        ImGui::SameLine();
        if (ImGui::SmallButton("127.0.0.1")) append_flag_if_missing(ed.args, sizeof(ed.args), "--host 127.0.0.1", "--host");
    }

    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Tùy chọn nâng cao (working_dir, stop_processes, cleanup, companions)")) {
        ImGui::InputText("Thư mục làm việc", ed.working_dir, sizeof(ed.working_dir));
        ImGui::SameLine();
        if (ImGui::Button("Chọn...##EdWorkDir")) {
            std::string picked = pick_folder_dialog_win(L"Chọn thư mục làm việc (working_dir)");
            if (!picked.empty()) strncpy_s(ed.working_dir, picked.c_str(), _TRUNCATE);
        }

        ImGui::InputText("Tiến trình dừng kèm", ed.stop_procs, sizeof(ed.stop_procs));
        ImGui::TextDisabled("Phân cách dấu phẩy (VD: llama-server.exe, litellm.exe). Hệ thống tự chặn deny-list/anti-cheat.");

        ImGui::Separator();
        ImGui::Text("Thư mục tạm dọn khi tắt AI (%zu):", ed.cleanup_dirs.size());
        ImGui::SameLine();
        if (ImGui::SmallButton("+ Thêm thư mục##EdCleanAdd")) {
            std::string picked = pick_folder_dialog_win(L"Chọn thư mục tạm để dọn khi dừng hết AI");
            if (!picked.empty()) ed.cleanup_dirs.push_back(picked);
        }
        for (size_t i = 0; i < ed.cleanup_dirs.size();) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::TextUnformatted(ed.cleanup_dirs[i].c_str());
            ImGui::SameLine();
            bool remove_it = ImGui::SmallButton("Xóa");
            ImGui::PopID();
            if (remove_it) {
                ed.cleanup_dirs.erase(ed.cleanup_dirs.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }

        if (ed.kind == "gguf") {
            ImGui::Separator();
            ImGui::Text("Tiến trình phụ trợ / RAG companions (%zu):", ed.companions.size());
            ImGui::SameLine();
            if (ImGui::SmallButton("+ Thêm Companion")) {
                ed.companions.emplace_back();
            }
            for (size_t i = 0; i < ed.companions.size();) {
                auto& cd = ed.companions[i];
                ImGui::PushID(5000 + static_cast<int>(i));
                ImGui::BeginChild("CompBox", ImVec2(680.0f * sc, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
                const ImGuiStyle& style = ImGui::GetStyle();
                const float comp_inner_w = ImGui::GetContentRegionAvail().x;
                auto comp_input_w = [&](const char* label, const char* btn_label, float min_w) {
                    const float lbl_w = ImGui::CalcTextSize(label).x;
                    const float btn_w = btn_label ? (ImGui::CalcTextSize(btn_label).x + style.FramePadding.x * 2.0f + style.ItemSpacing.x) : 0.0f;
                    const float overhead = lbl_w + style.ItemInnerSpacing.x + btn_w + 4.0f * sc;
                    return (std::max)(min_w * sc, comp_inner_w - overhead);
                };
                ImGui::SetNextItemWidth(260.0f * sc);
                ImGui::InputText("Tên", cd.name, sizeof(cd.name));
                ImGui::SameLine();
                ImGui::Checkbox("Console", &cd.show_console);
                ImGui::SameLine();
                bool remove_c = ImGui::SmallButton("Xóa companion");

                constexpr const char* kCompExeLbl = "Exe (trống = llama-server)";
                constexpr const char* kCompExeBtn = "Exe...";
                ImGui::SetNextItemWidth(comp_input_w(kCompExeLbl, kCompExeBtn, 200.0f));
                ImGui::InputText(kCompExeLbl, cd.exe_path, sizeof(cd.exe_path));
                ImGui::SameLine();
                if (ImGui::SmallButton(kCompExeBtn)) {
                    std::string p;
                    if (browse_exe_file(p)) strncpy_s(cd.exe_path, p.c_str(), _TRUNCATE);
                }

                constexpr const char* kCompModLbl = "Model .gguf (tùy chọn)";
                constexpr const char* kCompModBtn = "GGUF...";
                ImGui::SetNextItemWidth(comp_input_w(kCompModLbl, kCompModBtn, 200.0f));
                ImGui::InputText(kCompModLbl, cd.model_path, sizeof(cd.model_path));
                ImGui::SameLine();
                if (ImGui::SmallButton(kCompModBtn)) {
                    std::string p;
                    if (browse_gguf_file(p)) strncpy_s(cd.model_path, p.c_str(), _TRUNCATE);
                }

                constexpr const char* kCompArgsLbl = "Cờ args";
                ImGui::SetNextItemWidth(comp_input_w(kCompArgsLbl, nullptr, 240.0f));
                ImGui::InputText(kCompArgsLbl, cd.args, sizeof(cd.args));
                ImGui::EndChild();
                ImGui::PopID();
                if (remove_c) {
                    ed.companions.erase(ed.companions.begin() + static_cast<ptrdiff_t>(i));
                } else {
                    ++i;
                }
            }
        }
    }

    if (!ed.status_error.empty()) {
        ImGui::TextColored(colors::Red, "%s", ed.status_error.c_str());
    }

    ImGui::Separator();
    if (ImGui::Button("Lưu cấu hình")) {
        const std::string name_trimmed = trim_ascii_ws(ed.name);
        const std::string path_trimmed = trim_ascii_ws(ed.path);
        const std::string wd_trimmed = trim_ascii_ws(ed.working_dir);
        if (name_trimmed.empty() || path_trimmed.empty()) {
            ed.status_error = "Cần nhập đủ tên hiển thị và đường dẫn file.";
        } else {
            std::string save_err;
            bool not_loaded = false;
            const bool saved = state.enqueue_ai_profiles_update([&](AiProfilesConfig& updated) {
                AiProfileEntry entry;
                size_t found_idx = 0;
                if (ed.is_edit) {
                    auto& src_vec = ed.edit_is_ext ? updated.extensions : updated.profiles;
                    found_idx = find_entry_index_by_id(src_vec, ed.edit_id, ed.edit_fallback_index);
                    if (found_idx >= src_vec.size()) {
                        save_err = "Mục này đã bị xóa hoặc thay đổi trước đó — vui lòng mở lại.";
                        return false;
                    }
                    entry.id = src_vec[found_idx].id;
                } else {
                    entry.id = slugify_ai_id(name_trimmed, ed.kind == "script" ? "ext" : "model", updated);
                }

                entry.name = name_trimmed;
                entry.kind = ed.kind;
                entry.enabled = ed.enabled;
                if (ed.kind == "script") {
                    entry.script_path = path_trimmed;
                } else {
                    entry.model_path = path_trimmed;
                }
                entry.args = flatten_args_whitespace(ed.args);
                entry.working_dir = wd_trimmed;
                entry.show_console = ed.show_console;
                entry.stop_processes = split_csv(ed.stop_procs);
                entry.cleanup_dirs = ed.cleanup_dirs;
                entry.companions.clear();
                if (ed.kind == "gguf") {
                    for (const auto& cd : ed.companions) {
                        std::string cname = trim_ascii_ws(cd.name);
                        std::string cexe = trim_ascii_ws(cd.exe_path);
                        std::string cmodel = trim_ascii_ws(cd.model_path);
                        if (cname.empty() && cmodel.empty() && cexe.empty()) continue;
                        AiCompanionSpec spec;
                        spec.name = std::move(cname);
                        spec.exe_path = std::move(cexe);
                        spec.model_path = std::move(cmodel);
                        spec.args = flatten_args_whitespace(cd.args);
                        spec.show_console = cd.show_console;
                        entry.companions.push_back(std::move(spec));
                    }
                }

                if (ed.is_edit) {
                    auto& dst_vec = ed.edit_is_ext ? updated.extensions : updated.profiles;
                    dst_vec[found_idx] = std::move(entry);
                } else if (ed.kind == "script") {
                    updated.extensions.push_back(std::move(entry));
                } else {
                    updated.profiles.push_back(std::move(entry));
                }
                return true;
            }, "save_ai_profiles", &not_loaded);
            ed.status_error = not_loaded
                                  ? "Đang đồng bộ cấu hình AI từ dịch vụ nền — thử lại sau giây lát."
                                  : save_err;
            if (saved) {
                ImGui::CloseCurrentPopup();
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Hủy")) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void render_ai_discovery_modal(UiState& state, const UiSnapshotData& snap, AiDiscoveryState& disc) {
    constexpr const char* kModalTitle = "Quét AI có sẵn trên máy";
    if (disc.open_req) {
        ImGui::OpenPopup(kModalTitle);
        disc.open_req = false;
    }

    if (!ImGui::BeginPopupModal(kModalTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    const float sc = ui_scale_factor();
    ImGui::TextUnformatted("Chỉ kiểm tra PATH, Ollama mặc định và thư mục bạn chọn (độ sâu <= 2, bỏ qua symlink).");
    ImGui::SetNextItemWidth(450.0f * sc);
    ImGui::InputTextWithHint("##DiscDir", "Thư mục chứa llama-server / models .gguf / script...", disc.scan_dir, sizeof(disc.scan_dir));
    ImGui::SameLine();
    if (ImGui::Button("Chọn thư mục...")) {
        std::string picked = pick_folder_dialog_win(L"Chọn thư mục chứa Local AI");
        if (!picked.empty()) {
            strncpy_s(disc.scan_dir, picked.c_str(), _TRUNCATE);
            run_discovery_scan(disc, snap.ai_profiles);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Quét lại")) {
        run_discovery_scan(disc, snap.ai_profiles);
    }

    if (!disc.summary.empty()) {
        ImGui::TextDisabled("%s", disc.summary.c_str());
    }

    const bool has_valid_engine = path_exists_utf8(snap.ai_profiles.llama_server_exe);
    ImGui::BeginChild("DiscList", ImVec2(660.0f * sc, 250.0f * sc), ImGuiChildFlags_Borders);
    for (size_t i = 0; i < disc.items.size(); ++i) {
        auto& item = disc.items[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::Checkbox("##sel", &item.selected);
        ImGui::SameLine();
        draw_badge(item.kind == "engine" ? "ENGINE" : (item.kind == "gguf" ? "GGUF" : "SCRIPT"),
                   item.kind == "engine" ? colors::Green : (item.kind == "gguf" ? colors::Purple : colors::Cyan));
        ImGui::SameLine();
        ImGui::TextUnformatted(item.label.c_str());
        bool hovered = ImGui::IsItemHovered();
        if (item.already_added) {
            ImGui::SameLine();
            ImGui::TextDisabled("(đã có)");
            hovered |= ImGui::IsItemHovered();
        } else if (item.kind == "engine" && has_valid_engine) {
            ImGui::SameLine();
            ImGui::TextDisabled("(đã có engine khác)");
            hovered |= ImGui::IsItemHovered();
        }
        if (hovered) {
            ImGui::SetTooltip("%s", item.path.c_str());
        }
        ImGui::PopID();
    }
    ImGui::EndChild();

    if (ImGui::Button("Thêm các mục đã chọn")) {
        int added = 0;
        int checked = 0;
        int skipped_engine = 0;
        bool not_loaded = false;
        state.enqueue_ai_profiles_update([&](AiProfilesConfig& updated) {
            for (const auto& item : disc.items) {
                if (!item.selected) continue;
                ++checked;
                if (item.kind == "engine") {
                    if (updated.llama_server_exe.empty() || !path_exists_utf8(updated.llama_server_exe)) {
                        updated.llama_server_exe = item.path;
                        ++added;
                    } else {
                        ++skipped_engine;
                    }
                } else if (item.kind == "gguf") {
                    AiProfileEntry e;
                    e.id = slugify_ai_id(item.label, "model", updated);
                    e.name = item.label;
                    e.kind = "gguf";
                    e.enabled = true;
                    e.model_path = item.path;
                    e.args = item.default_args;
                    updated.profiles.push_back(std::move(e));
                    ++added;
                } else {
                    AiProfileEntry e;
                    e.id = slugify_ai_id(item.label, "ext", updated);
                    e.name = item.label;
                    e.kind = "script";
                    e.enabled = true;
                    e.script_path = item.path;
                    e.args = item.default_args;
                    e.show_console = true;
                    if (win::basename_lower(item.path) == "ollama.exe") {
                        e.stop_processes = {"ollama.exe", "ollama_llama_server.exe"};
                    }
                    updated.extensions.push_back(std::move(e));
                    ++added;
                }
            }
            return added > 0;
        }, "save_ai_profiles", &not_loaded);
        if (!not_loaded) {
            if (added > 0 && skipped_engine > 0) {
                state.push_toast("Đã lưu mục mới (bỏ qua engine vì llama-server.exe hiện tại vẫn hợp lệ; đổi trong 'Cài đặt AI')", true);
            } else if (added == 0 && checked > 0 && skipped_engine > 0) {
                state.push_toast("Không có mục mới (llama-server.exe hợp lệ đã được cấu hình sẵn; đổi trong 'Cài đặt AI')", false);
            }
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Đóng")) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void render_delete_confirm_modal(UiState& state, const UiSnapshotData& /*snap*/, DeleteConfirmState& del) {
    constexpr const char* kModalTitle = "Xác nhận xóa cấu hình AI";
    if (del.open_req) {
        ImGui::OpenPopup(kModalTitle);
        del.open_req = false;
    }

    if (!ImGui::BeginPopupModal(kModalTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    ImGui::Text("Bạn có chắc muốn xóa \"%s\" khỏi danh sách?", del.display_name.c_str());
    ImGui::TextDisabled("Chỉ xóa khỏi cấu hình ControlLocal, không xóa file model/script trên ổ cứng.");
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.20f, 0.22f, 1.0f));
    if (ImGui::Button("Xóa")) {
        bool not_loaded = false;
        const bool deleted = state.enqueue_ai_profiles_update([&](AiProfilesConfig& updated) {
            auto& vec = del.is_ext ? updated.extensions : updated.profiles;
            size_t idx = find_entry_index_by_id(vec, del.target_id, del.fallback_index);
            if (idx >= vec.size()) return false;
            vec.erase(vec.begin() + static_cast<ptrdiff_t>(idx));
            return true;
        }, "save_ai_profiles", &not_loaded);
        if (!not_loaded) {
            if (!deleted) {
                state.push_toast("Mục cần xóa không còn tồn tại trong danh sách", false);
            }
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::Button("Hủy")) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void render_classifier_settings_modal(UiState& state, const UiSnapshotData& /*snap*/, ClassifierModalState& st) {
    constexpr const char* kModalTitle = "Cài đặt Local AI & Classifier";
    if (st.open_req) {
        ImGui::OpenPopup(kModalTitle);
        st.open_req = false;
    }

    if (!ImGui::BeginPopupModal(kModalTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        return;
    }

    const float sc = ui_scale_factor();
    ImGui::TextColored(colors::Yellow, "Khuyến nghị: Dùng model 3B-8B chuyên gọi tool / JSON thay vì model thuần code.");
    ImGui::Separator();

    ImGui::SetNextItemWidth(460.0f * sc);
    ImGui::InputText("llama-server.exe", st.llama_exe, sizeof(st.llama_exe));
    ImGui::SameLine();
    if (ImGui::Button("Chọn exe...")) {
        std::string p;
        if (browse_exe_file(p)) strncpy_s(st.llama_exe, p.c_str(), _TRUNCATE);
    }
    const std::string llama_trimmed = trim_ascii_ws(st.llama_exe);
    const std::string model_trimmed = trim_ascii_ws(st.model_path);
    if (!llama_trimmed.empty() && !path_exists_utf8(llama_trimmed)) {
        ImGui::TextColored(colors::Red, "Không tìm thấy llama-server.exe tại đường dẫn này.");
    }

    ImGui::Checkbox("Bật AI Classifier on-demand (tự tắt sau khi phân loại)", &st.enabled);
    ImGui::SetNextItemWidth(460.0f * sc);
    ImGui::InputText("Classifier .gguf", st.model_path, sizeof(st.model_path));
    ImGui::SameLine();
    if (ImGui::Button("Chọn model...")) {
        std::string p;
        if (browse_gguf_file(p)) strncpy_s(st.model_path, p.c_str(), _TRUNCATE);
    }
    if (!model_trimmed.empty() && !path_exists_utf8(model_trimmed)) {
        ImGui::TextColored(colors::Red, "Không tìm thấy file model Classifier.");
    }
    if (st.enabled && (llama_trimmed.empty() || model_trimmed.empty())) {
        ImGui::TextColored(colors::Yellow, "Cần chọn đủ llama-server.exe và Classifier .gguf để kích hoạt Classifier.");
    }

    ImGui::SetNextItemWidth(160.0f * sc);
    ImGui::InputInt("Cổng Classifier", &st.port);
    const bool port_ok = (st.port >= 1024 && st.port <= 65535);
    if (!port_ok) {
        ImGui::TextColored(colors::Red, "Cổng hợp lệ phải nằm trong khoảng 1024-65535.");
    }
    ImGui::TextDisabled("Cờ Classifier (%zu/1023 byte):", std::strlen(st.extra_args));
    ImGui::InputTextMultiline("##ClsArgs", st.extra_args, sizeof(st.extra_args), ImVec2(560.0f * sc, 56.0f * sc));

    ImGui::BeginDisabled(!port_ok);
    if (ImGui::Button("Lưu cấu hình")) {
        const std::string flat_cls_args = flatten_args_whitespace(st.extra_args);
        if (state.enqueue_ai_profiles_update([&](AiProfilesConfig& updated) {
            updated.llama_server_exe = llama_trimmed;
            updated.classifier.enabled = st.enabled;
            updated.classifier.model_path = model_trimmed;
            updated.classifier.port = st.port;
            updated.classifier.extra_args = flat_cls_args;
            return true;
        })) {
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Hủy")) {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void import_ai_profiles_dialog(UiState& state, const UiSnapshotData& /*snap*/) {
    std::string path;
    if (!browse_file_open(path, L"JSON Config (*.json)\0*.json\0All Files (*.*)\0*.*\0")) return;
    auto j_opt = win::read_json_file(std::filesystem::path(win::utf8_to_wide(path)));
    if (!j_opt || !j_opt->is_object()) {
        state.push_toast("Không đọc được file JSON hợp lệ", false);
        return;
    }

    const auto& j = *j_opt;
    int imported = 0;
    int skipped_empty = 0;
    bool changed_meta = false;
    std::string err_toast;
    bool saved = false;
    bool not_loaded = false;

    try {
        saved = state.enqueue_ai_profiles_update([&](AiProfilesConfig& updated) {
            if (j.contains("profiles") || j.contains("extensions") || j.contains("classifier") || j.contains("llama_server_exe")) {
                AiProfilesConfig incoming = j.get<AiProfilesConfig>();
                incoming.llama_server_exe = trim_ascii_ws(incoming.llama_server_exe);
                incoming.classifier.model_path = trim_ascii_ws(incoming.classifier.model_path);
                if (!incoming.llama_server_exe.empty() &&
                    incoming.llama_server_exe != updated.llama_server_exe &&
                    (updated.llama_server_exe.empty() || !path_exists_utf8(updated.llama_server_exe))) {
                    updated.llama_server_exe = incoming.llama_server_exe;
                    changed_meta = true;
                }
                if (auto cit = j.find("classifier"); cit != j.end() && cit->is_object()) {
                    const auto& cj = *cit;
                    const bool inc_has_model = !incoming.classifier.model_path.empty();
                    const bool cur_has_valid_model = !updated.classifier.model_path.empty() && path_exists_utf8(updated.classifier.model_path);
                    if (inc_has_model && (!cur_has_valid_model || path_exists_utf8(incoming.classifier.model_path))) {
                        if (updated.classifier.model_path != incoming.classifier.model_path) {
                            updated.classifier.model_path = incoming.classifier.model_path;
                            changed_meta = true;
                        }
                        if (cj.contains("enabled") && cj["enabled"].is_boolean() &&
                            updated.classifier.enabled != incoming.classifier.enabled) {
                            updated.classifier.enabled = incoming.classifier.enabled;
                            changed_meta = true;
                        }
                        if (cj.contains("port") && incoming.classifier.port >= 1024 && incoming.classifier.port <= 65535 &&
                            updated.classifier.port != incoming.classifier.port) {
                            updated.classifier.port = incoming.classifier.port;
                            changed_meta = true;
                        }
                        std::string flat_cls = flatten_args_whitespace(incoming.classifier.extra_args);
                        if (cj.contains("extra_args") && !flat_cls.empty() &&
                            updated.classifier.extra_args != flat_cls) {
                            updated.classifier.extra_args = std::move(flat_cls);
                            changed_meta = true;
                        }
                        if (cj.contains("recommendation_note") && !incoming.classifier.recommendation_note.empty() &&
                            updated.classifier.recommendation_note != incoming.classifier.recommendation_note) {
                            updated.classifier.recommendation_note = incoming.classifier.recommendation_note;
                            changed_meta = true;
                        }
                    } else if (!cur_has_valid_model) {
                        if (cj.contains("port") && incoming.classifier.port >= 1024 && incoming.classifier.port <= 65535 &&
                            updated.classifier.port != incoming.classifier.port) {
                            updated.classifier.port = incoming.classifier.port;
                            changed_meta = true;
                        }
                        std::string flat_cls = flatten_args_whitespace(incoming.classifier.extra_args);
                        if (cj.contains("extra_args") && !flat_cls.empty() &&
                            updated.classifier.extra_args != flat_cls) {
                            updated.classifier.extra_args = std::move(flat_cls);
                            changed_meta = true;
                        }
                    }
                }
                auto import_entry = [&](AiProfileEntry e) {
                    e.name = trim_ascii_ws(e.name);
                    e.model_path = trim_ascii_ws(e.model_path);
                    e.script_path = trim_ascii_ws(e.script_path);
                    e.working_dir = trim_ascii_ws(e.working_dir);
                    if (e.model_path.empty() && e.script_path.empty()) {
                        ++skipped_empty;
                        return;
                    }
                    e.kind = (e.kind == "script" || (e.model_path.empty() && !e.script_path.empty())) ? "script" : "gguf";
                    e.args = flatten_args_whitespace(e.args);
                    if (e.kind == "gguf") {
                        for (auto& c : e.companions) {
                            c.name = trim_ascii_ws(c.name);
                            c.exe_path = trim_ascii_ws(c.exe_path);
                            c.model_path = trim_ascii_ws(c.model_path);
                            c.args = flatten_args_whitespace(c.args);
                        }
                    } else {
                        e.companions.clear();
                    }
                    e.id = slugify_ai_id(e.name.empty() ? e.id : e.name, e.kind == "script" ? "ext" : "model", updated);
                    if (e.kind == "script") updated.extensions.push_back(std::move(e));
                    else updated.profiles.push_back(std::move(e));
                    ++imported;
                };
                for (auto& e : incoming.profiles) import_entry(std::move(e));
                for (auto& e : incoming.extensions) import_entry(std::move(e));
            } else if (j.contains("model_path") || j.contains("script_path")) {
                AiProfileEntry e = j.get<AiProfileEntry>();
                e.name = trim_ascii_ws(e.name);
                e.model_path = trim_ascii_ws(e.model_path);
                e.script_path = trim_ascii_ws(e.script_path);
                e.working_dir = trim_ascii_ws(e.working_dir);
                if (e.model_path.empty() && e.script_path.empty()) {
                    err_toast = "JSON profile thiếu model_path hoặc script_path";
                    return false;
                }
                e.kind = (e.kind == "script" || (e.model_path.empty() && !e.script_path.empty())) ? "script" : "gguf";
                e.args = flatten_args_whitespace(e.args);
                if (e.kind == "gguf") {
                    for (auto& c : e.companions) {
                        c.name = trim_ascii_ws(c.name);
                        c.exe_path = trim_ascii_ws(c.exe_path);
                        c.model_path = trim_ascii_ws(c.model_path);
                        c.args = flatten_args_whitespace(c.args);
                    }
                } else {
                    e.companions.clear();
                }
                e.id = slugify_ai_id(e.name.empty() ? e.id : e.name, e.kind == "script" ? "ext" : "model", updated);
                if (e.kind == "script") {
                    updated.extensions.push_back(std::move(e));
                } else {
                    updated.profiles.push_back(std::move(e));
                }
                imported = 1;
            } else {
                err_toast = "JSON không đúng định dạng Local AI profile";
                return false;
            }
            return imported > 0 || changed_meta;
        }, "save_ai_profiles", &not_loaded);
    } catch (const std::exception& e) {
        state.push_toast(std::string("Lỗi đọc cấu trúc JSON: ") + e.what(), false);
        return;
    }

    if (not_loaded) {
        return;
    }
    if (!err_toast.empty()) {
        state.push_toast(err_toast, false);
    } else if (saved) {
        if (imported > 0) {
            std::string msg = "Đã nhập " + std::to_string(imported) + " profile/extension từ JSON";
            if (skipped_empty > 0) msg += " (bỏ qua " + std::to_string(skipped_empty) + " mục thiếu đường dẫn)";
            state.push_toast(msg, true);
        } else {
            state.push_toast("Đã cập nhật thông tin engine/classifier từ JSON", true);
        }
    } else if (skipped_empty > 0) {
        state.push_toast("Bỏ qua " + std::to_string(skipped_empty) + " mục thiếu model_path/script_path", false);
    } else {
        state.push_toast("File JSON không chứa profile hoặc thay đổi mới để nhập", false);
    }
}

void export_ai_profiles_to_json_impl(UiState& state, const nlohmann::json& j, const wchar_t* default_name) {
    std::string path;
    if (!browse_file_save(path, L"JSON Config (*.json)\0*.json\0All Files (*.*)\0*.*\0", default_name, L"json")) return;
    if (win::write_json_file_atomic(std::filesystem::path(win::utf8_to_wide(path)), j)) {
        state.push_toast("Đã xuất JSON cấu hình Local AI", true);
    } else {
        state.push_toast("Không ghi được file JSON", false);
    }
}

void export_ai_profiles_dialog(UiState& state, const AiProfilesConfig& cfg) {
    export_ai_profiles_to_json_impl(state, nlohmann::json(cfg), L"ai_profiles_export.json");
}

void export_single_ai_entry_dialog(UiState& state, const AiProfileEntry& entry) {
    std::string base = sanitize_filename(entry.id.empty() ? "ai_profile" : entry.id);
    std::wstring def = win::utf8_to_wide(base + ".json");
    export_ai_profiles_to_json_impl(state, nlohmann::json(entry), def.c_str());
}

} // namespace cl::ui
