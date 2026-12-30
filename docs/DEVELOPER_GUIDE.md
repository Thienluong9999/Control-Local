# Control Local — Developer & Maintainer Guide

This guide covers repository layout, step-by-step extension recipes, build/test commands, thread-safety conventions, and non-negotiable security invariants.

---

## 1. Repository Layout

```text
Control Local/
├── CMakeLists.txt
├── LICENSE                          # Apache License 2.0
├── README.md                        # Overview & User Guide
├── docs/
│   ├── ARCHITECTURE.md              # Runtime architecture & IPC reference
│   └── DEVELOPER_GUIDE.md           # This file
├── config/
│   ├── actions.json                 # Action definitions & default SafetyTiers
│   ├── ai_profiles.json             # Public template for GGUF / script profiles
│   ├── ai_profiles.local.json       # Gitignored local overrides (user machine only)
│   ├── ai_rules.md                  # System prompt for process classification
│   ├── storage_ai_rules.md          # System prompt for manual storage advice
│   ├── tool_grammar.gbnf            # GBNF schema for process/action proposals
│   ├── storage_grammar.gbnf         # GBNF schema for storage advice
│   ├── gatekeeper_model.json        # Embedded 16-feature Tiny-ML GBDT model
│   ├── rules.json                   # Generic default thresholds & polling template (ram_is_flex_dual: false, ai_emergency_ram_free_gb: 0.8)
│   ├── rules.local.json             # Gitignored per-machine calibrated overrides (e.g., Flex Dual RAM limits)
│   └── safety_allowlist.json        # Allowlisted services & Anti-Cheat deny-list
├── scripts/
│   ├── build.ps1                    # CMake + MSVC Release/Debug builder (static /MT CRT)
│   ├── install_elevated_task.ps1    # 1-time UAC setup for ControlLocalElevated
│   ├── set_autostart.ps1            # Enable/disable HKCU Run auto-start for ControlLocal.exe --daemon
│   ├── uninstall.ps1                # Clean uninstaller script (optional -PurgeData)
│   └── package_release.ps1          # Package standalone portable Release .zip (single ControlLocal.exe)
├── src/
│   ├── main_app.cpp                 # Multi-call entry point (--daemon / --ui / --elevated / --install-task / --uninstall) + Per-Monitor DPI v2
│   ├── common/                      # Shared types, config loader, keep-alive IPC, setup_uninstall.cpp, storage_match.hpp, Win32 helpers
│   ├── controllers/                 # 8 IHwController implementations + registry
│   ├── daemon/                      # Telemetry, Tiny-ML, SafetyGuard, AiBridge, StorageScanner, fps_metrics.*, fps_etw.*, fps_overlay.*, Tray/HUD
│   ├── elevated/                    # --elevated mode (strictly allowlisted: standby, service, read-only storage, fps-etw-start/stop)
│   └── ui/                          # --ui mode: DX11 + Dear ImGui dashboard & panels (4 main tabs + Settings/Logs)
│       ├── panels/                  # Tab panels (panel_rules_ml.cpp hosts the 2-column Settings Hub)
│       └── settings/                # Modular Settings Hub (auto-globbed by CMake UI_SETTINGS_SOURCES)
│           ├── settings_registry.hpp
│           ├── settings_general.cpp
│           ├── settings_osd.cpp
│           ├── settings_minibar.cpp
│           ├── settings_automation.cpp
│           ├── settings_permissions.cpp
│           └── settings_advanced.cpp
├── tests/                           # C++ unit & regression tests (CTest, incl. test_fps_metrics.cpp)
└── tools/
    └── train_gatekeeper.py          # Hardware-adaptive offline GBDT trainer (24-case safety suite, --ram-gb, --vram-mb)
```

---

## 2. Step-by-Step Extension Recipes

### A. Adding a New `IHwController`
1. Create `src/controllers/<name>_ctrl.cpp` implementing `IHwController` (`id()`, `supported_actions()`, `execute()`, `rollback()`).
2. Declare the factory function in `src/controllers/controller_registry.hpp`.
3. Add the `.cpp` file to `cl_core` in `CMakeLists.txt`.
4. Add each action's default tier and description to `config/actions.json`.
5. Register the controller instance in `src/daemon/main_daemon.cpp` via `registry.register_controller(...)`.
6. Enforce `SafetyGuard` checks for any sensitive or destructive action and return a `rollback_token` if reversible.

### B. Adding a New IPC Command
1. Keep request/response JSON payloads compact (well under the `kMaxFrameBytes = 524288` 512 KB cap).
2. Add any new structs and `to_json` / `from_json` helpers in `src/common/types.hpp` (using `json_get_opt` so missing keys stay safe).
3. Add an `else if (cmd == "your_command")` handler in `src/daemon/main_daemon.cpp`.
4. Respect lock acquisition order (see Section 4) and avoid blocking the IPC accept thread on long-running work (dispatch to a worker thread and poll status).
5. Add a round-trip test in `tests/test_ipc_config.cpp` or a dedicated test file.

### C. Adding / Organizing UI Tabs & Panels
Current Dashboard panels (auto-globbed from `src/ui/panels/*.cpp`):
- `render_panel_monitor` (`Tổng quan`)
- `render_panel_apps` (`Ứng dụng`: unified `Đang chạy` + `render_startup_subtab` for `Khởi động`)
- `render_panel_hardware_ai` (`GPU & Local AI`)
- `render_panel_storage` (`Dọn rác & File`)
- `render_panel_settings` (`Cài đặt & Nhật ký`: `Cài đặt` + `render_approvals_subtab` for `Duyệt AI & Nhật ký`)

To add a new panel:
1. Create `src/ui/panels/panel_<name>.cpp` following the pattern in `src/ui/ui_state.hpp` (CMake auto-globs `src/ui/panels/*.cpp`).
2. Add the sidebar entry and tab dispatch in `src/ui/main_ui.cpp` (plus optional `--tab=<name>` CLI support).
3. Use `ImGuiListClipper` for any table or list that can exceed ~50 rows.
4. Never call Win32 privileged APIs or filesystem deletion directly from `src/ui/` — always go through `cl::ipc::IpcClient`.

### D. Adding a Tiny-ML Feature / Retraining
1. Update `TinyGatekeeper::extract_features()` in `src/daemon/tiny_ml.cpp` and `csv_header()` if changing feature count.
2. Mirror the exact feature ordering and normalization in `tools/train_gatekeeper.py`.
3. Update `tests/test_tiny_ml.cpp` to cover boundary inputs and verify inference latency stays sub-millisecond.
4. Re-run the hardware-adaptive trainer (auto-detects host RAM/VRAM by default, or pass explicit overrides for target profiles) and verify `ctest`:
   ```powershell
   python tools/train_gatekeeper.py --cold-start
   python tools/train_gatekeeper.py --cold-start --ram-gb 16 --vram-mb 8192 --pure-python
   ```

### E. Adding an Allowlisted Elevated Command (`ControlLocal.exe --elevated`)
1. Add a strictly scoped command handler in `src/elevated/main_elevated.cpp` (both `--from-task` JSON dispatch and optional CLI flag for testing).
2. Validate the request `nonce`, parameters, and allowlist before performing any operation.
3. Keep storage commands **strictly read-only** — never add `DeleteFileW`, `RemoveDirectoryW`, or `SHFileOperationW` to `src/elevated/main_elevated.cpp`.
4. Write compact JSON output and exit immediately so the elevated process retains 0 MB RAM.

### F. Adding a New Settings Module
The `Cài đặt` tab hosts a 2-column Modular Settings Hub (`src/ui/panels/panel_rules_ml.cpp`) that renders only the active module.

1. Create `src/ui/settings/settings_<name>.cpp` implementing `void render_settings_<name>(SettingsContext& ctx)`. CMake auto-globs `src/ui/settings/*.cpp` via `UI_SETTINGS_SOURCES`.
2. Declare the function and add one `{id, title, subtitle, render_settings_<name>}` entry in `all_settings_modules()` inside `src/ui/settings/settings_registry.hpp`.
3. Optionally handle deep-linking in `src/ui/main_ui.cpp` using `--section=<id>` (and `kMsgSwitchTab` if switching an already-open Dashboard window).

### G. Adding a New Customizable Gaming OSD Metric
1. Add a `bool show_<metric> = false;` field (and update `to_json` / `from_json` using `json_get_opt`) in `OsdMetricsConfig` inside `src/common/types.hpp`, and mirror its default in `config/rules.json`.
2. Update the shared formatters (`build_gpu_line`, `build_cpu_line`, `build_sys_line`) and `FpsOverlay` (`src/daemon/fps_overlay.cpp`) layout measurement, `PaintKey` dirty-check, and rendering across all 4 layouts (`card`, `msi`, `strip`, `minimal`) so the window auto-fits tightly when toggled.
3. Add the corresponding checkbox (and optional preset toggle) inside `src/ui/settings/settings_osd.cpp` so changes auto-save via `update_osd_config`. If it should also be toggleable from the System Tray, add an item under `Chọn chỉ số nhanh` in `src/daemon/tray_and_hud.cpp`.
4. Add JSON round-trip assertions in `tests/test_ipc_config.cpp` (plus `tests/test_fps_metrics.cpp` if adding derived metrics like `low_01pct_fps`) and verify `ctest` passes.

---

## 3. Build, Test & Verification Commands

```powershell
# Build Release (0 errors, 0 /W4 warnings expected)
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\build.ps1" -Config Release

# Run full CTest suite (7/7 tests)
ctest --test-dir "build" --output-on-failure

# Package standalone portable Release .zip (static /MT CRT — no VC++ Redistributable required)
# Automatically excludes local overrides (config/rules.local.json, config/ai_profiles.local.json), logs, and runtime data.
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\package_release.ps1"

# Check daemon RAM footprint (target: < 15 MB idle, 0 MiB dGPU VRAM)
Get-Process ControlLocal -ErrorAction SilentlyContinue | Select-Object Name, Id, @{N='RAM_MB';E={[math]::Round($_.WorkingSet64/1MB,1)}}
nvidia-smi --query-gpu=memory.used,memory.free,utilization.gpu --format=csv
```

---

## 4. Non-Negotiable Invariants

1. **Lock Ordering:** When acquiring multiple daemon mutexes, always follow the strict order:
   ```text
   state_mtx -> profiles_mtx -> safety_mtx
   ```
   Never invert this order or hold UI/state locks while performing disk I/O, IPC round-trips, or spawning child processes.
2. **Anti-Cheat Safety (Forbidden APIs & User-Mode CPU Temp):** Never introduce any of the following anywhere in tracked source code:
   - `PROCESS_VM_READ`, `PROCESS_VM_WRITE`, `PROCESS_ALL_ACCESS`
   - `WinRing0` or any kernel/Ring-0 driver (**including for CPU temperature** — keep CPU thermal reads strictly user-mode via Windows PDH `\Thermal Zone Information(*)` and gracefully show `N/A` when unsupported)
   - `SetWindowsHook` / global keyboard-mouse hooks
   - `CreateRemoteThread` or DLL injection
3. **Storage & Privilege Separation:**
   - `src/elevated/main_elevated.cpp` MUST contain zero user file-deletion APIs.
   - `storage/delete_paths` MUST reject any `origin != "user"` and validate every canonical path via `SafetyGuard::is_path_safe_to_delete()`.
   - Permanent deletion MUST require both `permanent: true` and `confirm_permanent: true`.
4. **Storage Safety Allowlist & Scope Isolation (Non-Negotiable):**
   - Only the deterministic C++ Verified Junk allowlist may assign `risk == "safe"`. Local AI (`apply_ai_advice`) may explain items or downgrade to `"keep"`, and MUST NEVER promote a non-`"safe"` candidate to `"safe"`.
   - Default `duplicates` and `large_files` cleanup scans MUST NOT traverse OS/app/game install directories (`should_prune_user_cleanup_dir_w()`) and `duplicates` MUST exclude binary/system/VM extensions (`is_system_or_app_binary_ext_w()`).
5. **Public Repository Hygiene:** Never commit personal paths, local overrides (`config/rules.local.json`, `config/ai_profiles.local.json`), logs (`logs/`), runtime state (`data/`), or machine-specific hardware/app names. Keep `config/rules.json` generic (`ram_is_flex_dual: false`, `ram_dual_channel_limit_gb: 0.0`, `ai_emergency_ram_free_gb: 0.8`, `ai_emergency_ram_sustain_sec: 5`); place per-machine Flex Dual overrides only in gitignored `config/rules.local.json`.
6. **Compiler & Clean-Code Discipline:** Build with `/W4 /permissive- /utf-8` on MSVC C++20 and keep warnings at zero. Keep comments concise and free of decorative `====` / `----` divider banners.
7. **Performance Engineering Invariants (v1.4.0+):**
   - **No periodic `EmptyWorkingSet` loops** in the daemon and **no Frame-1 UI trim** right after first render; working-set trimming may run only at meaningful idle/state transitions (once after daemon startup stabilizes, Mini Bar hide, entering `SELF_SHED`, storage scan end/cancel, or UI minimize/prolonged unfocus).
   - **No per-process Registry opens** inside telemetry polling loops — batch-read `UserGpuPreferences` once per scan cycle via `win::load_all_user_gpu_prefs()`.
   - **No periodic `schtasks.exe` spawning** — use `GetFileAttributesW` on `%WINDIR%\System32\Tasks\ControlLocalElevated` for status checks, reserving `schtasks.exe` strictly for explicit install/uninstall actions.
   - **Keep-alive overlapped IPC must honor `stop_event_`** on every wait (`OVERLAPPED` read/write/connect) so daemon shutdown never hangs waiting on an idle connected Dashboard pipe.
   - **Keep `pdh_igpu_query_` lazy & UI-gated** (`include_igpu == true` only while the Dashboard is open) and keep UI snapshot reads zero-copy via `std::shared_ptr<const UiSnapshotData>`.
8. **Gaming OSD & ETW Invariants (v1.4.1+):**
   - **Zero DWM blur-behind:** `FpsOverlay` must use flat premultiplied ARGB `UpdateLayeredWindow` only — never `DwmEnableBlurBehindWindow`, Acrylic, or Mica.
   - **Zero `d3d11.dll` in daemon:** keep `FpsOverlay` and `FpsEtwMonitor` pure Win32 / GDI DIB with zero graphics DLL dependencies.
   - **Zero game hooks or memory reads:** FPS telemetry must come strictly from kernel-filtered ETW events (never DirectX/Vulkan hooks, DLL injection, or `PROCESS_VM_READ`).
   - **ETW stopped when idle:** `FpsEtwMonitor` must stop whenever the daemon is in desktop Mini Bar mode with no game/preview active so idle CPU stays near `~0.03%`.
   - **4 Hz dirty-checked timer:** kill the `FpsOverlay` redraw timer completely while hidden and reallocate the DIB buffer only on size or DPI change.
9. **Local AI Isolation & Contention-Aware Safety (v1.5.1+):**
   - **Managed vs External AI separation:** Never add global process kills (`kill_processes_by_name_fast("llama-server.exe")`) to automatic `stop_ai`, `thermal_protect`, or default user `Stop AI`. Route automated stops through `stop_managed_local_ai()`, filter forbidden system/self/shell/anti-cheat names on `stop_processes`/`force_all`, and allow `force_all: true` strictly when `req.origin == "user"` (gated by the UI confirmation modal).
   - **Lifecycle serialization & anti-PID-reuse:** Hold `g_lifecycle_mtx -> g_ai_mtx` across `start_profile`, `stop_ai`, and `stop_managed_local_ai`. Track `{pid, creation_time}` (`query_process_creation_time` / `is_same_process_instance`), validate PID strings with `parse_strict_pid` (never `std::stoul`), check `AssignProcessToJobObject`/`ResumeThread` strictly, and invoke `cmd.exe`/`powershell.exe` via explicit `System32` paths.
   - **`cleanup_dirs` safety gate:** Never clean profile directories while any managed or external AI process is still running (`!is_local_ai_running(nullptr)`). Gate every root via `SafetyGuard::is_path_safe_to_delete` and reject `FILE_ATTRIBUTE_REPARSE_POINT` on roots and children.
   - **Internal classifier & `AiBridge` protection:** Always register the port-`8089` classifier PID via `register_internal_classifier_pid()` (checked via `is_internal_classifier_pid()`) and clear it to `0` after termination. Keep pre-flight port/VRAM/AI contention checks, early exit on dead process handle, and strict JSON `status == "ok"` `/health` parsing.
   - **Working-set, EcoQoS & Pause protection:** Keep `is_local_ai_process()` and `is_internal_classifier_pid()` protected in `SafetyGuard::is_protected_process(..., for_kill=false)`, `MemoryController::trim_background_apps`, `BackgroundController::pause_bg_group`, and the `eco_trim` loop.
   - **Wall-clock timers, atomics & IPC merge:** Keep `self_shed_active` as `std::atomic<bool>`, publish fresh `telemetry`/`top_processes` before trim/EcoQoS/thermal/shed, reset sustain timers in `ManualPause`/`AiCoding`, enforce the `3s` `ml_shed_since_ms` sustain gate, serialize `audit.jsonl` via `audit_io_mtx_`, use deep non-null partial JSON merge with `poll_interval_normal_ms >= 250` and monotonic calibration bounds (`clamp_rules_bounds`), and close/reset `g_ai_job` in `stop_managed_local_ai()` after `TerminateJobObject` completes cleanly.
   - **Optional Local AI defaults & behavior (v1.5.2+):** Keep `config/ai_profiles.json` empty (`profiles: []`, `extensions: []`, `classifier.enabled: false`) and `AiClassifierConfig::enabled = false` so non-AI machines stay clean. Gate Local AI chrome via `is_local_ai_configured()` / `HudState::ai_configured` (using `has_non_ws()`, refreshed via `push_hud_state_now()` on `save_ai_profiles`) and gate classifier UI, IPC (`trigger_ai_classify`, `storage_ai_analyze` returning `{started: false}` without background threads/tray spam), and daemon auto-wake (`WakeAiClassify`) separately via `is_ai_classifier_ready()`. Validate file paths with `std::filesystem::is_regular_file(..., ec)` + `has_non_ws()` / `trim_ascii_ws()` (never unguarded `exists()`, including `config.cpp`, `win_utils.cpp`, `gpu_routing_ctrl.cpp`, `ai_bridge.cpp`, `launch_companions()`, `system_tool_path()`, and `find_ollama_exe_utf8()`), keep `launch_companions()` reporting skipped/failed companion counts, keep `args` buffers large enough for real MoE commands (`2048` bytes multiline), normalize newlines via `flatten_args_whitespace()` on save and launch, lock kind-mismatched presets during edit mode, initialize STA COM (`CoInitializeEx`) and set `hwndOwner` in Win32 file/folder dialogs, scale all `panel_hardware_ai.cpp` / `local_ai_modals.cpp` fixed sizes with `sc` (and use `ImGuiChildFlags_AutoResizeY` + `CalcTextSize`-derived input widths on `CompBox`), track modal edit/delete/toggle targets by `id` (with index fallback only for empty legacy IDs), route all `save_ai_profiles` UI mutations through `UiState::enqueue_ai_profiles_update()` (`has_ai_profiles_loaded_` + leak-safe `pending_ai_saves_` guard with `1000 ms` `query_extras` retry on failure so startup defaults, rapid double-clicks, modal saves, and `query_extras` never wipe or revert edits), avoid clobbering an existing valid engine/classifier or emitting no-op saves during JSON import, and keep discovery scanning strictly opt-in (regular files only, reparse-point safe, skip drive roots on auto-fill, group split GGUF shards with `is_secondary_gguf_shard()`).
   - **Adaptive AI RAM prep, CLI hook & config hot-reload (v1.5.3+):** Keep `compute_ai_prep_plan()` capped at `<= 80%` total RAM and `memory/prepare_for_ai` strictly non-destructive (never closes apps; respects `user_pinned` by default via `!trim_pinned`; skips `high_perf` on battery). Keep `estimate_gguf_total_gb()` reparse-point safe when summing split GGUF shards. Keep `maybe_hot_reload_configs()` atomic/tolerant of half-written JSON (`try_load_*` returns `false` without clobbering live config) and keep `ControlLocal.exe --prep-ai` fast-failing (`1.5s` ping) with zero DX11 DLL loads.
   - **WDDM VRAM fallback & ML/telemetry hygiene:** Keep the user-mode PDH `\GPU Process Memory(*)\Dedicated Usage` fallback (filtered by NVIDIA DXGI LUID) for WDDM `~0ULL` responses. Exclude `is_local_ai_process()` from `bg_heavy_ram_gb` and `unknown_heavy_count`, exclude idle browser/IDE/chat apps from `non_ai_gpu_contending`, mask `f6` to `0.0` when `ai_running && !non_ai_gpu_contending`, restrict passive `data/telemetry.csv` logging to `OperatingMode::Auto`, and restrict `weight = 5.0` Gold Labels to valid `reject_proposal` and `tiny_ml`/`spark_ai` rollback. Keep `train_gatekeeper.py` passing all 24 Safety Regression Suite cases on both numpy and `--pure-python`.
