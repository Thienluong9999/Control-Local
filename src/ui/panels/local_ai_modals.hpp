#pragma once

#include <string>
#include <vector>

#include "ui/ui_state.hpp"

namespace cl::ui {

struct CompanionDraft {
    char name[128]{};
    char exe_path[512]{};
    char model_path[512]{};
    char args[1024]{};
    bool show_console = false;
};

struct ProfileEditorState {
    bool open_req = false;
    bool is_edit = false;
    bool edit_is_ext = false;
    std::string edit_id;
    size_t edit_fallback_index = 0;

    std::string kind = "gguf"; // "gguf" | "script"
    char name[128]{};
    char path[512]{};
    char args[2048]{};
    char working_dir[512]{};
    char stop_procs[512]{};
    bool show_console = false;
    bool enabled = true;
    std::vector<std::string> cleanup_dirs;
    std::vector<CompanionDraft> companions;
    std::string status_error;
};

struct DiscoveredAiItem {
    std::string label;
    std::string kind; // "engine" | "gguf" | "script"
    std::string path;
    std::string default_args;
    bool already_added = false;
    bool selected = false;
};

struct AiDiscoveryState {
    bool open_req = false;
    bool scanned = false;
    char scan_dir[512]{};
    std::vector<DiscoveredAiItem> items;
    std::string summary;
};

struct DeleteConfirmState {
    bool open_req = false;
    bool is_ext = false;
    std::string target_id;
    size_t fallback_index = 0;
    std::string display_name;
};

struct ClassifierModalState {
    bool open_req = false;
    char llama_exe[512]{};
    char model_path[512]{};
    char extra_args[1024]{};
    int port = 8089;
    bool enabled = false;
};

bool browse_exe_file(std::string& out_path);
bool browse_gguf_file(std::string& out_path);
bool browse_script_file(std::string& out_path);
std::string slugify_ai_id(const std::string& name, const char* prefix, const AiProfilesConfig& cfg);
bool ai_entry_file_ok(const AiProfileEntry& entry, const AiProfilesConfig& cfg, std::string* out_reason = nullptr);

void begin_add_profile(ProfileEditorState& ed, const std::string& kind);
void begin_edit_profile(ProfileEditorState& ed, const AiProfileEntry& entry, bool is_ext, size_t fallback_index);
void begin_clone_profile(ProfileEditorState& ed, const AiProfileEntry& entry, const AiProfilesConfig& cfg);
void begin_ai_discovery(AiDiscoveryState& disc, const AiProfilesConfig& cfg);
void begin_classifier_settings(ClassifierModalState& st, const AiProfilesConfig& cfg);

void render_profile_editor_modal(UiState& state, const UiSnapshotData& snap, ProfileEditorState& ed);
void render_ai_discovery_modal(UiState& state, const UiSnapshotData& snap, AiDiscoveryState& disc);
void render_delete_confirm_modal(UiState& state, const UiSnapshotData& snap, DeleteConfirmState& del);
void render_classifier_settings_modal(UiState& state, const UiSnapshotData& snap, ClassifierModalState& st);

void import_ai_profiles_dialog(UiState& state, const UiSnapshotData& snap);
void export_ai_profiles_dialog(UiState& state, const AiProfilesConfig& cfg);
void export_single_ai_entry_dialog(UiState& state, const AiProfileEntry& entry);

} // namespace cl::ui
