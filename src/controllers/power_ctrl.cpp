#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <powrprof.h>

#include <string>

namespace cl {

namespace {

// Standard Windows Power Plan GUIDs (works on any Windows 10/11 PC)
const GUID kGuidHighPerf   = {0x8c5e7fda, 0xe8bf, 0x4a96, {0x9a, 0x85, 0xa6, 0xe2, 0x3a, 0x8c, 0x63, 0x5c}};
const GUID kGuidBalanced   = {0x381b4222, 0xf694, 0x41f0, {0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e}};
const GUID kGuidPowerSaver = {0xa1841308, 0x3541, 0x4fab, {0xbc, 0x81, 0xf7, 0x15, 0x56, 0xf2, 0x0b, 0x4a}};

// Dynamically match a registered power scheme by friendly name keyword (supports OEM custom plans)
bool find_power_scheme_by_keyword(const std::string& keyword_lower, GUID& out_guid) {
    DWORD idx = 0;
    while (true) {
        GUID g{};
        DWORD gsz = sizeof(g);
        if (PowerEnumerate(nullptr, nullptr, nullptr, ACCESS_SCHEME, idx++,
                           reinterpret_cast<UCHAR*>(&g), &gsz) != ERROR_SUCCESS) {
            break;
        }
        DWORD name_sz = 0;
        PowerReadFriendlyName(nullptr, &g, nullptr, nullptr, nullptr, &name_sz);
        if (name_sz > 0) {
            std::vector<UCHAR> buf(name_sz);
            if (PowerReadFriendlyName(nullptr, &g, nullptr, nullptr, buf.data(), &name_sz) == ERROR_SUCCESS) {
                std::wstring wname(reinterpret_cast<const wchar_t*>(buf.data()));
                std::string lname = win::to_lower_ascii(win::wide_to_utf8(wname));
                if (lname.find(keyword_lower) != std::string::npos) {
                    out_guid = g;
                    return true;
                }
            }
        }
    }
    return false;
}

constexpr wchar_t kPersonalizeKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

std::string guid_to_string(const GUID& g) {
    wchar_t buf[64]{};
    StringFromGUID2(g, buf, 64);
    return win::wide_to_utf8(buf);
}

bool string_to_guid(const std::string& s, GUID& out) {
    return SUCCEEDED(CLSIDFromString(win::utf8_to_wide(s).c_str(), &out));
}

bool get_transparency(bool& out) {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kPersonalizeKey, 0, KEY_READ, &hkey) != ERROR_SUCCESS) return false;
    DWORD val = 1, sz = sizeof(val), type = 0;
    LONG st = RegQueryValueExW(hkey, L"EnableTransparency", nullptr, &type, reinterpret_cast<BYTE*>(&val), &sz);
    RegCloseKey(hkey);
    if (st != ERROR_SUCCESS) return false;
    out = (val != 0);
    return true;
}

bool set_transparency(int enabled) {
    HKEY hkey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kPersonalizeKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hkey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = enabled ? 1u : 0u;
    LONG st = RegSetValueExW(hkey, L"EnableTransparency", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    RegCloseKey(hkey);
    return st == ERROR_SUCCESS;
}

class PowerPlanController final : public IHwController {
public:
    explicit PowerPlanController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "power"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"power", "set_plan", SafetyTier::Tier0Auto, "Switch Windows power plan (high_perf|balanced|power_saver)"},
            {"power", "set_transparency", SafetyTier::Tier0Auto, "Set Windows transparency effect (0|1)"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        if (req.action == "set_plan") {
            std::string plan = win::to_lower_ascii(json_param(req.params, "plan", req.target));
            GUID target_guid{};
            bool has_guid = false;
            if (plan == "high_perf" || plan == "high" || plan == "performance") {
                has_guid = find_power_scheme_by_keyword("high performance", target_guid) ||
                           find_power_scheme_by_keyword("ultimate", target_guid);
                if (!has_guid) { target_guid = kGuidHighPerf; has_guid = true; }
                plan = "high_perf";
            } else if (plan == "power_saver" || plan == "saver" || plan == "eco") {
                has_guid = find_power_scheme_by_keyword("power saver", target_guid) ||
                           find_power_scheme_by_keyword("balanced", target_guid);
                if (!has_guid) { target_guid = kGuidPowerSaver; has_guid = true; }
                plan = "power_saver";
            } else if (plan == "balanced" || plan == "default") {
                has_guid = find_power_scheme_by_keyword("balanced", target_guid);
                if (!has_guid) { target_guid = kGuidBalanced; has_guid = true; }
                plan = "balanced";
            } else {
                return {false, false, "", "Unknown power plan: " + plan, ""};
            }

            GUID* prev_ptr = nullptr;
            std::string prev_guid_str;
            if (PowerGetActiveScheme(nullptr, &prev_ptr) == ERROR_SUCCESS && prev_ptr) {
                prev_guid_str = guid_to_string(*prev_ptr);
                LocalFree(prev_ptr);
            }

            DWORD st = PowerSetActiveScheme(nullptr, &target_guid);
            if (st != ERROR_SUCCESS) {
                // Fallback to first available enumerated OEM scheme if standard GUID isn't registered
                GUID fallback{};
                DWORD fsz = sizeof(fallback);
                if (PowerEnumerate(nullptr, nullptr, nullptr, ACCESS_SCHEME, 0,
                                   reinterpret_cast<UCHAR*>(&fallback), &fsz) == ERROR_SUCCESS) {
                    st = PowerSetActiveScheme(nullptr, &fallback);
                }
            }
            if (st != ERROR_SUCCESS) {
                return {false, false, "", "PowerSetActiveScheme failed err=" + std::to_string(st), ""};
            }
            nlohmann::json rb = {{"controller", "power"}, {"action", "set_plan"}, {"prev_guid", prev_guid_str}};
            return {true, false, "", "Switched power plan to " + plan, prev_guid_str.empty() ? "" : rb.dump()};
        }

        if (req.action == "set_transparency") {
            int val = json_param(req.params, "enabled", -1);
            if (val < 0 && !req.target.empty()) {
                val = (req.target == "1" || win::to_lower_ascii(req.target) == "true") ? 1 : 0;
            }
            if (val != 0 && val != 1) return {false, false, "", "Invalid transparency value (0|1)", ""};
            bool prev = true;
            get_transparency(prev);
            if (!set_transparency(val)) {
                return {false, false, "", "Failed to update EnableTransparency registry key", ""};
            }
            nlohmann::json rb = {{"controller", "power"}, {"action", "set_transparency"}, {"prev_enabled", prev ? 1 : 0}};
            return {true, false, "", std::string("Transparency ") + (val ? "enabled" : "disabled"), rb.dump()};
        }

        return {false, false, "", "Unknown power action: " + req.action, ""};
    }

    ActionResult rollback(const std::string& rollback_token) override {
        try {
            auto j = nlohmann::json::parse(rollback_token);
            std::string act = json_param(j, "action", "");
            if (act == "set_plan") {
                GUID g{};
                if (!string_to_guid(json_param(j, "prev_guid", ""), g)) {
                    return {false, false, "", "Invalid previous power plan GUID", ""};
                }
                if (PowerSetActiveScheme(nullptr, &g) != ERROR_SUCCESS) {
                    return {false, false, "", "Failed to restore previous power plan", ""};
                }
                return {true, false, "", "Restored previous power plan", ""};
            }
            if (act == "set_transparency") {
                int prev = json_param(j, "prev_enabled", 1);
                if (!set_transparency(prev)) {
                    return {false, false, "", "Failed to restore transparency setting", ""};
                }
                return {true, false, "", "Restored transparency setting", ""};
            }
        } catch (...) {}
        return {false, false, "", "Malformed power rollback token", ""};
    }

private:
    std::shared_ptr<ControllerContext> ctx_;
};

} // namespace

std::unique_ptr<IHwController> make_power_plan_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<PowerPlanController>(std::move(ctx));
}

} // namespace cl
