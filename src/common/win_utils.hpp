#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

namespace cl::win {

std::wstring utf8_to_wide(std::string_view s);
std::string wide_to_utf8(std::wstring_view ws);

// Canonical lowercase with '\' separators and trimmed whitespace/quotes
std::string canonical_path(std::string_view path);
std::string basename_lower(std::string_view path);
std::string to_lower_ascii(std::string_view s);

int64_t now_epoch_ms();
int current_local_hour();
std::string generate_id(std::string_view prefix = "");

std::filesystem::path self_exe_path();
std::filesystem::path exe_dir();
std::filesystem::path project_root();

bool read_text_file(const std::filesystem::path& path, std::string& out);
bool write_text_file_atomic(const std::filesystem::path& path, std::string_view content);
bool append_line_file(const std::filesystem::path& path, std::string_view line);

std::optional<nlohmann::json> read_json_file(const std::filesystem::path& path);
bool write_json_file_atomic(const std::filesystem::path& path, const nlohmann::json& j, int indent = 2);

bool is_running_as_admin();
bool is_elevated_task_installed(const std::wstring& task_name = L"ControlLocalElevated");
bool trigger_elevated_task(const std::wstring& task_name = L"ControlLocalElevated");
bool is_autostart_enabled(const std::wstring& name = L"ControlLocalDaemon");
bool set_autostart_enabled(bool enabled, const std::wstring& name = L"ControlLocalDaemon");
bool launch_self_elevated_arg(const std::wstring& args);

// Safe user-mode process helpers (never use PROCESS_VM_READ/WRITE/ALL_ACCESS)
std::vector<uint32_t> find_pids_by_name(std::string_view exe_name_ci);
bool query_process_image_path(uint32_t pid, std::string& out_path);
bool query_process_creation_time(uint32_t pid, uint64_t& out_ct_100ns);
bool is_same_process_instance(uint32_t pid, uint64_t expected_ct_100ns);
bool parse_strict_pid(std::string_view s, uint32_t& out_pid);
bool is_process_running(uint32_t pid);
bool terminate_process_fast(uint32_t pid, uint32_t exit_code = 1);
int kill_processes_by_name_fast(std::string_view exe_name_ci);
std::string parse_exe_from_command(std::string_view cmd);

// DirectX UserGpuPreferences helper (HKCU, user-mode)
std::unordered_map<std::string, int> load_all_user_gpu_prefs();
int get_user_gpu_pref_raw(const std::string& exe_path, bool* exists = nullptr);
bool set_user_gpu_pref_raw(const std::string& exe_path, int gpu_pref); // 0 deletes entry

} // namespace cl::win
