#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace cl {

namespace {

constexpr wchar_t kGpuPrefsSubKey[] = L"Software\\Microsoft\\DirectX\\UserGpuPreferences";

bool is_excluded_game_exe(const std::string& filename_lower) {
    static const char* kBadSubstrs[] = {
        "unins", "crashreport", "crashhandler", "ue4prereq", "ueprereq",
        "vcredist", "dxsetup", "vc_redist", "setup", "installer",
        "unitycrashhandler", "bugsplat", "easyanticheat_setup"
    };
    for (const char* s : kBadSubstrs) {
        if (filename_lower.find(s) != std::string::npos) return true;
    }
    return false;
}

class GpuRoutingController final : public IHwController {
public:
    explicit GpuRoutingController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "gpu"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"gpu", "set_gpu_pref", SafetyTier::Tier2RequireApproval, "Set HKCU DirectX UserGpuPreferences (1=iGPU, 2=RTX, 0=default)"},
            {"gpu", "scan_game_dir", SafetyTier::Tier0Auto, "Scan a directory for game executables"},
            {"gpu", "list_gpu_prefs", SafetyTier::Tier0Auto, "List UserGpuPreferences entries"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        if (req.action == "set_gpu_pref") {
            std::string target = req.target;
            if (target.empty()) return {false, false, "", "Missing target exe_path", ""};
            int gpu_pref = json_param(req.params, "gpu_pref", 0);
            if (gpu_pref < 0 || gpu_pref > 2) {
                return {false, false, "", "Invalid gpu_pref (must be 0, 1, or 2)", ""};
            }
            if (req.origin != "user" && ctx_ && ctx_->is_user_pinned && ctx_->is_user_pinned(target)) {
                return {false, false, "", "Blocked: app is user_pinned", ""};
            }
            bool existed = false;
            int prev_pref = win::get_user_gpu_pref_raw(target, &existed);
            if (!win::set_user_gpu_pref_raw(target, gpu_pref)) {
                return {false, false, "", "Failed to update HKCU UserGpuPreferences", ""};
            }
            nlohmann::json rb = {
                {"controller", "gpu"},
                {"action", "set_gpu_pref"},
                {"exe_path", target},
                {"prev_gpu_pref", existed ? prev_pref : 0}
            };
            std::string label = (gpu_pref == 2) ? "Discrete GPU (dGPU)" : (gpu_pref == 1 ? "Integrated GPU (iGPU)" : "System default");
            return {true, false, "", "Set GPU pref for " + win::basename_lower(target) + " -> " + label, rb.dump()};
        }

        if (req.action == "scan_game_dir") {
            std::string dir = req.target.empty() ? json_param(req.params, "dir", "") : req.target;
            if (dir.empty()) return {false, false, "", "Missing directory path", ""};
            std::error_code ec;
            std::filesystem::path root(win::utf8_to_wide(dir));
            if (!std::filesystem::is_directory(root, ec) || ec) {
                return {false, false, "", "Directory does not exist: " + dir, ""};
            }
            nlohmann::json found = nlohmann::json::array();
            auto opts = std::filesystem::directory_options::skip_permission_denied;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(root, opts, ec)) {
                if (ec) { ec.clear(); continue; }
                std::error_code entry_ec;
                if (!entry.is_regular_file(entry_ec) || entry_ec) continue;
                auto ext = win::to_lower_ascii(win::wide_to_utf8(entry.path().extension().wstring()));
                if (ext != ".exe") continue;
                std::string fname = win::to_lower_ascii(win::wide_to_utf8(entry.path().filename().wstring()));
                if (is_excluded_game_exe(fname)) continue;
                auto sz = entry.file_size(ec);
                if (ec || sz < 64 * 1024) continue;
                found.push_back(win::wide_to_utf8(entry.path().wstring()));
                if (found.size() >= 64) break;
            }
            return {true, false, "", found.dump(), ""};
        }

        if (req.action == "list_gpu_prefs") {
            auto list = ctx_ ? list_gpu_preferences(*ctx_) : std::vector<GpuPrefEntry>{};
            return {true, false, "", nlohmann::json(list).dump(), ""};
        }

        return {false, false, "", "Unknown gpu action: " + req.action, ""};
    }

    ActionResult rollback(const std::string& rollback_token) override {
        try {
            auto j = nlohmann::json::parse(rollback_token);
            std::string exe = json_param(j, "exe_path", "");
            int prev = json_param(j, "prev_gpu_pref", 0);
            if (exe.empty()) return {false, false, "", "Invalid GPU rollback token", ""};
            if (!win::set_user_gpu_pref_raw(exe, prev)) {
                return {false, false, "", "Failed to restore UserGpuPreferences", ""};
            }
            return {true, false, "", "Restored GPU pref for " + win::basename_lower(exe), ""};
        } catch (...) {
            return {false, false, "", "Malformed GPU rollback token", ""};
        }
    }

private:
    std::shared_ptr<ControllerContext> ctx_;
};

} // namespace

std::vector<GpuPrefEntry> list_gpu_preferences(const ControllerContext& ctx) {
    std::vector<GpuPrefEntry> out;
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kGpuPrefsSubKey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return out;
    }
    DWORD idx = 0;
    wchar_t name_buf[2048]{};
    BYTE data_buf[2048]{};
    while (true) {
        DWORD name_len = static_cast<DWORD>(std::size(name_buf));
        DWORD data_len = sizeof(data_buf);
        DWORD type = 0;
        if (RegEnumValueW(hkey, idx++, name_buf, &name_len, nullptr, &type, data_buf, &data_len) != ERROR_SUCCESS) {
            break;
        }
        if (type != REG_SZ) continue;
        std::string exe = win::wide_to_utf8(std::wstring_view(name_buf, name_len));
        std::string exe_low = win::to_lower_ascii(exe);
        if (exe_low.size() < 4 || exe_low.substr(exe_low.size() - 4) != ".exe") continue;
        std::wstring val(reinterpret_cast<const wchar_t*>(data_buf), data_len / sizeof(wchar_t));
        int pref = 0;
        auto pos = val.find(L"GpuPreference=");
        if (pos != std::wstring::npos && pos + 14 < val.size()) {
            if (val[pos + 14] == L'2') pref = 2;
            else if (val[pos + 14] == L'1') pref = 1;
        }
        bool pinned = ctx.is_user_pinned ? ctx.is_user_pinned(exe) : false;
        out.push_back({exe, pref, pinned});
    }
    RegCloseKey(hkey);
    std::sort(out.begin(), out.end(), [](const GpuPrefEntry& a, const GpuPrefEntry& b) {
        if (a.gpu_pref != b.gpu_pref) return a.gpu_pref > b.gpu_pref;
        return win::canonical_path(a.exe_path) < win::canonical_path(b.exe_path);
    });
    return out;
}

std::unique_ptr<IHwController> make_gpu_routing_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<GpuRoutingController>(std::move(ctx));
}

} // namespace cl
