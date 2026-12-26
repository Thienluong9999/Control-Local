#pragma once

#include <string_view>
#include <vector>

#include "ui/ui_state.hpp"

namespace cl::ui {

struct SettingsContext {
    UiState& state;
    const UiSnapshotData& snap;
    RulesConfig& draft;
    float sc = 1.0f;
    bool& slider_active;
};

struct SettingsModule {
    const char* id;
    const char* title;
    const char* subtitle;
    void (*render)(SettingsContext& ctx);
};

void render_settings_general(SettingsContext& ctx);
void render_settings_osd(SettingsContext& ctx);
void render_settings_minibar(SettingsContext& ctx);
void render_settings_automation(SettingsContext& ctx);
void render_settings_permissions(SettingsContext& ctx);
void render_settings_advanced(SettingsContext& ctx);

inline const std::vector<SettingsModule>& all_settings_modules() {
    static const std::vector<SettingsModule> kModules = {
        {"general",     "Hệ thống & Ngưỡng",     "RAM, nhiệt độ & tự tắt AI",     render_settings_general},
        {"osd",         "Gaming OSD (MSI)",      "FPS, chỉ số, giao diện & trễ",  render_settings_osd},
        {"mini_bar",    "Mini Hardware Bar",     "Vị trí cạnh, Flex RAM & phím",  render_settings_minibar},
        {"automation",  "Tự động hóa & Tiny-ML", "Huấn luyện & hồ sơ ứng dụng",   render_settings_automation},
        {"permissions", "Quyền & Gỡ cài đặt",    "Auto-start, Admin & gỡ bỏ",     render_settings_permissions},
        {"advanced",    "Nâng cao",              "SELF_SHED, chu kỳ & chuyên gia", render_settings_advanced},
    };
    return kModules;
}

inline int find_settings_module_index(std::string_view id) {
    const auto& mods = all_settings_modules();
    for (size_t i = 0; i < mods.size(); ++i) {
        if (id == mods[i].id) return static_cast<int>(i);
    }
    return 0;
}

} // namespace cl::ui
