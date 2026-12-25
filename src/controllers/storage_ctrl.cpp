#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace cl {

namespace {

uint64_t compute_path_bytes(const std::wstring& path_w) {
    DWORD attr = GetFileAttributesW(path_w.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return 0;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(path_w.c_str(), GetFileExInfoStandard, &fad)) {
            return (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
        }
        return 0;
    }
    uint64_t total = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(
             path_w, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (ec) { ec.clear(); continue; }
        if (entry.is_symlink(ec)) { ec.clear(); continue; }
        if (entry.is_regular_file(ec)) {
            total += entry.file_size(ec);
        }
        ec.clear();
    }
    return total;
}

bool remove_tree_no_symlinks(const std::filesystem::path& p, std::string& err) {
    std::error_code ec;
    DWORD attr = GetFileAttributesW(p.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return true; // already gone
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        err = "Refused to delete reparse point";
        return false;
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        if (!DeleteFileW(p.c_str())) {
            // Clear read-only attribute and retry once
            SetFileAttributesW(p.c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
            if (!DeleteFileW(p.c_str())) {
                err = "DeleteFileW failed err=" + std::to_string(GetLastError());
                return false;
            }
        }
        return true;
    }

    // Recursively delete children without following junctions/symlinks
    std::wstring pattern = p.wstring();
    if (!pattern.empty() && pattern.back() != L'\\') pattern.push_back(L'\\');
    pattern.push_back(L'*');

    WIN32_FIND_DATAW ffd{};
    HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &ffd,
                                    FindExSearchNameMatch, nullptr, 0);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            std::wstring_view name(ffd.cFileName);
            if (name == L"." || name == L"..") continue;
            std::filesystem::path child = p / std::wstring(name);
            if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                continue; // Never traverse or delete symlinks/junctions
            }
            std::string child_err;
            remove_tree_no_symlinks(child, child_err);
        } while (FindNextFileW(hFind, &ffd));
        FindClose(hFind);
    }

    if (!RemoveDirectoryW(p.c_str())) {
        SetFileAttributesW(p.c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
        if (!RemoveDirectoryW(p.c_str())) {
            err = "RemoveDirectoryW failed err=" + std::to_string(GetLastError());
            return false;
        }
    }
    return true;
}

bool is_cache_container_dir(const std::string& raw_path) {
    std::string c = win::canonical_path(raw_path);
    while (c.size() > 3 && c.back() == '\\') c.pop_back();
    static constexpr const char* kSuffixes[] = {
        "\\windows\\temp",
        "\\appdata\\local\\temp",
        "\\appdata\\local\\crashdumps",
        "\\appdata\\local\\d3dscache",
        "\\appdata\\local\\nvidia\\dxcache",
        "\\appdata\\local\\pip\\cache",
        "\\appdata\\local\\npm-cache",
        "\\appdata\\roaming\\npm-cache",
        "\\appdata\\local\\nuget\\v3-cache",
        "\\appdata\\local\\yarn\\cache",
        "\\user data\\default\\cache"
    };
    for (const char* s : kSuffixes) {
        std::string_view sv(s);
        if (c.size() >= sv.size() && c.compare(c.size() - sv.size(), sv.size(), sv) == 0) {
            return true;
        }
    }
    return false;
}

bool send_to_recycle_bin(const std::wstring& path_w, std::string& err) {
    DWORD attr = GetFileAttributesW(path_w.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        err = "Path does not exist";
        return false;
    }
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        err = "Refused to recycle reparse point";
        return false;
    }

    // SHFileOperationW requires double-null-terminated string
    std::wstring double_null = path_w;
    double_null.push_back(L'\0');
    double_null.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = double_null.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    int rc = SHFileOperationW(&op);
    if (rc != 0 || op.fAnyOperationsAborted) {
        err = "SHFileOperationW failed code=" + std::to_string(rc);
        return false;
    }
    return true;
}

class StorageController final : public IHwController {
public:
    explicit StorageController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "storage"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"storage", "delete_paths", SafetyTier::Tier2RequireApproval, "Move validated paths to Recycle Bin (default) or permanently delete when explicitly confirmed (user-only)"},
            {"storage", "open_in_explorer", SafetyTier::Tier0Auto, "Reveal a file or folder in Windows Explorer"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        if (req.action == "open_in_explorer") {
            std::string p = req.target.empty() ? json_param(req.params, "path", "") : req.target;
            if (p.empty()) return {false, false, "", "Missing path for open_in_explorer", ""};
            std::wstring pw = win::utf8_to_wide(p);
            DWORD attr = GetFileAttributesW(pw.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES) {
                return {false, false, "", "Path does not exist: " + p, ""};
            }
            std::wstring args = (attr & FILE_ATTRIBUTE_DIRECTORY)
                                    ? (L"\"" + pw + L"\"")
                                    : (L"/select,\"" + pw + L"\"");
            HINSTANCE res = ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            bool ok = reinterpret_cast<intptr_t>(res) > 32;
            return {ok, false, "", ok ? ("Opened in Explorer: " + p) : "Failed to launch explorer.exe", ""};
        }

        if (req.action == "delete_paths") {
            // Double defense-in-depth: controller also rejects non-user origins
            if (req.origin != "user") {
                return {false, false, "", "Blocked: storage deletion is strictly user-only", ""};
            }

            bool permanent = json_param(req.params, "permanent", false);
            bool confirm_permanent = json_param(req.params, "confirm_permanent", false);
            if (permanent && !confirm_permanent) {
                return {false, false, "", "Rejected: permanent=true requires explicit confirm_permanent=true", ""};
            }

            std::vector<std::string> paths;
            if (req.params.is_object()) {
                auto it = req.params.find("paths");
                if (it != req.params.end() && it->is_array()) {
                    for (const auto& item : *it) {
                        if (item.is_string()) paths.push_back(item.get<std::string>());
                    }
                }
            }
            if (paths.empty() && !req.target.empty()) {
                paths.push_back(req.target);
            }
            if (paths.empty()) {
                return {false, false, "", "No paths provided for delete_paths", ""};
            }

            int deleted = 0;
            int blocked = 0;
            int failed = 0;
            uint64_t freed_bytes = 0;
            std::string first_err;

            for (const auto& raw_p : paths) {
                std::wstring pw = win::utf8_to_wide(raw_p);
                DWORD attr = GetFileAttributesW(pw.c_str());

                // For well-known Temp/Cache container directories, clean children individually
                // so the container stays intact and locked in-use files don't abort the entire folder.
                if (attr != INVALID_FILE_ATTRIBUTES &&
                    (attr & FILE_ATTRIBUTE_DIRECTORY) &&
                    !(attr & FILE_ATTRIBUTE_REPARSE_POINT) &&
                    is_cache_container_dir(raw_p)) {
                    std::wstring pat = pw;
                    if (!pat.empty() && pat.back() != L'\\') pat.push_back(L'\\');
                    pat.push_back(L'*');
                    WIN32_FIND_DATAW ffd{};
                    HANDLE hFind = FindFirstFileExW(pat.c_str(), FindExInfoBasic, &ffd,
                                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
                    if (hFind != INVALID_HANDLE_VALUE) {
                        do {
                            std::wstring_view nm(ffd.cFileName);
                            if (nm == L"." || nm == L"..") continue;
                            if (ffd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                            std::wstring child_w = pw;
                            if (!child_w.empty() && child_w.back() != L'\\') child_w.push_back(L'\\');
                            child_w.append(nm);
                            std::string child_utf8 = win::wide_to_utf8(child_w);
                            if (ctx_ && ctx_->is_path_safe_to_delete) {
                                std::string reason;
                                if (!ctx_->is_path_safe_to_delete(child_utf8, reason)) {
                                    ++blocked;
                                    continue;
                                }
                            }
                            uint64_t sz = compute_path_bytes(child_w);
                            std::string op_err;
                            bool ok = permanent ? remove_tree_no_symlinks(std::filesystem::path(child_w), op_err)
                                                : send_to_recycle_bin(child_w, op_err);
                            if (ok) {
                                ++deleted;
                                freed_bytes += sz;
                            } else {
                                ++failed;
                                if (first_err.empty()) first_err = "Skipped locked/failed item: " + child_utf8;
                            }
                        } while (FindNextFileW(hFind, &ffd));
                        FindClose(hFind);
                    }
                    continue;
                }

                if (ctx_ && ctx_->is_path_safe_to_delete) {
                    std::string reason;
                    if (!ctx_->is_path_safe_to_delete(raw_p, reason)) {
                        ++blocked;
                        if (first_err.empty()) first_err = "Blocked (" + reason + "): " + raw_p;
                        continue;
                    }
                }

                uint64_t sz = compute_path_bytes(pw);
                std::string op_err;
                bool ok = permanent ? remove_tree_no_symlinks(std::filesystem::path(pw), op_err)
                                    : send_to_recycle_bin(pw, op_err);
                if (ok) {
                    ++deleted;
                    freed_bytes += sz;
                } else {
                    ++failed;
                    if (first_err.empty()) first_err = op_err + ": " + raw_p;
                }
            }

            double freed_mb = static_cast<double>(freed_bytes) / (1024.0 * 1024.0);
            std::ostringstream oss;
            oss.precision(1);
            oss << std::fixed;
            oss << (permanent ? "Permanent delete: " : "Moved to Recycle Bin: ")
                << deleted << " item(s) (~" << freed_mb << " MB)";
            if (blocked > 0) oss << ", blocked=" << blocked;
            if (failed > 0) oss << ", failed=" << failed;
            if (!first_err.empty() && (blocked > 0 || failed > 0)) {
                oss << " [" << first_err << "]";
            }

            bool overall_ok = (deleted > 0 && failed == 0);
            return {overall_ok, false, "", oss.str(), ""};
        }

        return {false, false, "", "Unknown storage action: " + req.action, ""};
    }

    ActionResult rollback(const std::string&) override {
        return {false, false, "", "Restore recycled items from the Windows Recycle Bin if needed", ""};
    }

private:
    std::shared_ptr<ControllerContext> ctx_;
};

} // namespace

std::unique_ptr<IHwController> make_storage_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<StorageController>(std::move(ctx));
}

} // namespace cl
