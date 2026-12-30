# Control Local — System Architecture

This document describes the runtime architecture, privilege boundaries, IPC contract, safety model, embedded ML engine, Local AI bridge, and Storage/Search subsystem of **Control Local**.

---

## 1. Single-EXE Multi-Call Architecture & 3-Process Privilege Boundaries

Control Local ships as **one standalone native C++20 binary (`ControlLocal.exe`)** that dispatches in `src/main_app.cpp` into isolated runtime process roles (with `/DELAYLOAD` on `d3d11.dll`, `d3dcompiler_47.dll`, `dwmapi.dll`, and `comdlg32.dll` so background and elevated processes never load graphics DLLs):

```mermaid
flowchart TB
    subgraph USER_UI["ControlLocal.exe --ui (User-Mode, On-Demand, Flip-Model DX11 on iGPU)"]
        DASH["Flip-Model DX11 + Dear ImGui Dashboard\n60 FPS VSync adaptive + MsgWaitForMultipleObjects idle\nZero-copy shared_ptr<const UiSnapshotData> (exits -> 0 MB RAM)"]
    end

    subgraph USER_DAEMON["ControlLocal.exe --daemon (User-Mode, Persistent, ~8-14 MB RAM, <0.5% CPU, 0 MiB VRAM)"]
        IPC["Persistent Keep-Alive Overlapped Named Pipe IPC\n\\\\.\\pipe\\ControlLocalIPC"]
        TEL["Telemetry (Win32 + Lazy PDH iGPU + DXGI + NVML)"]
        ML["Tiny-ML Gatekeeper\n16-Feature GBDT (zero Python)"]
        SAFE["SafetyGuard\n3-Tier + Immutable Deny-Lists + Audit/Rollback"]
        REG["ControllerRegistry\n8 IHwController Implementations"]
        SCAN["StorageScanner\nParallel FindFirstFileExW + 3-Stage CNG SHA-256"]
        AI["AiBridge (Manual / Wake Only)\nGBNF Grammar + Kill-on-Close Job Object"]
        HUD["System Tray + Mini Hardware Bar (Ctrl+Alt+H)\nCached HFONTs + dirty-checked redraw"]
        FPS["FpsEtwMonitor + FpsMetricsEngine\nGameActivityDetector + FpsOverlay (0 MiB VRAM)"]
    end

    subgraph ELEV["ControlLocal.exe --elevated --from-task (Scheduled Task, On-Demand, Zero Persistent RAM)"]
        ALLOW["Strictly Allowlisted Commands:\n1. purge-standby\n2. service start|stop (allowlisted only)\n3. storage-deep-scan (READ-ONLY NTFS MFT / FindFirstFileExW)\n4. fps-etw-start / fps-etw-stop (ETW session control)"]
    end

    DASH <-->|"4-byte LE framed JSON (keep-alive)"| IPC
    IPC --> SAFE
    IPC --> SCAN
    IPC --> AI
    TEL --> ML
    ML --> SAFE
    AI --> SAFE
    SAFE --> REG
    REG -.->|"elevated_req.json + nonce"| ALLOW
    SCAN -.->|"READ-ONLY deep scan / MFT search"| ALLOW
    ALLOW -.->|"elevated_res.json / elevated_scan_out.json"| REG
```

### Multi-Call Modes, Privilege & DPI Guarantees
| Runtime Role (`ControlLocal.exe`) | Privilege | Lifetime | Storage Access |
|---|---|---|---|
| Default / `--daemon` | Standard User | Persistent (background) | User-mode read + `origin == "user"` only delete via `SafetyGuard` |
| `--ui` | Standard User | On-demand (closes cleanly) | None directly (IPC client only) |
| `--elevated --from-task` | Highest (1-time Scheduled Task) | Runs 1 command & exits | **Strictly READ-ONLY** (`GENERIC_READ` + `FSCTL_ENUM_USN_DATA`, zero user-file deletion APIs; only consumes its own `data/elevated_req.json` nonce file) |
| `--install-task` | Elevates via UAC once | Registers `ControlLocalElevated` & exits | None (Task Scheduler registration only) |
| `--uninstall` (`--confirmed`, `--purge-data`) | Standard User (elevates only if removing task) | Removes processes, `HKCU\Run` + `StartupApproved\Run`, GPU pref, optional task & data, then exits | Removes `config/*.local.json`, `data/`, `logs/` only when `--purge-data` is passed |

`src/main_app.cpp` enables **Per-Monitor DPI Awareness v2** (`SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)`, dynamically resolved from `user32.dll`) so both the Mini Hardware Bar and the Dashboard scale sharply across mixed-DPI displays. First-run setup and uninstall helpers live in `src/common/setup_uninstall.cpp`.

### User-Mode Telemetry & Cross-PC Edge Cases (`src/daemon/`)
- **CPU Metadata & Boost Clock:** Reads `ProcessorNameString` and base `~MHz` once at startup from `HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0`, plus physical/logical core counts via `GetLogicalProcessorInformationEx` / `GetSystemInfo`. Computes real-time boost clock (`base_cpu_mhz * (% Processor Performance / 100)`) via PDH `\Processor Information(_Total)\% Processor Performance` (fallback to `CallNtPowerInformation`).
- **User-Mode CPU Temperature:** Queries PDH `\Thermal Zone Information(*)\High Precision Temperature` (fallback to `\Temperature`) inside the lightweight always-on PDH query (`pdh_fast_query_`, ~0.05 ms/s, zero Ring-0 driver). Filters readings to `15.0..115.0°C` and sets `cpu_temp_available = false` (`N/A`) on desktop motherboards that omit ACPI thermal zones.
- **Intel & AMD iGPU Telemetry (Lazy On-Demand):** `query_igpu_luid_tokens()` collects DXGI hardware adapter LUIDs where `VendorId != 0x10DE` (skipping software adapters), covering both Intel and AMD Radeon integrated GPUs. The `\GPU Engine(*)\Utilization Percentage` counter lives in a separate lazily initialized `pdh_igpu_query_` and is only collected when `include_igpu == true` (i.e., while the Dashboard is open), eliminating ~2 s startup overhead and idle CPU waste when the Dashboard is closed.
- **Single-Read GPU Preferences & Zero-Spawn Task Checks:** `win::load_all_user_gpu_prefs()` opens `HKCU\Software\Microsoft\DirectX\UserGpuPreferences` once per telemetry scan cycle (replacing per-process Registry opens). `is_elevated_task_installed()` checks `%WINDIR%\System32\Tasks\ControlLocalElevated` via `GetFileAttributesW` (~0.01 ms, zero `schtasks.exe` spawning).
- **Dynamic Fixed Drives & Desktop AC Detection:** Discovers fixed drives dynamically via `GetLogicalDriveStringsW` + `GetDriveTypeW == DRIVE_FIXED` (capped at 8). Detects battery-less desktops via `BatteryFlag & 128` (`has_battery = false`).
- **NVIDIA NVML Integration, WDDM PDH Fallback & GPU Name Caching:** `telemetry_nvml.cpp` dynamically loads `nvml.dll` (`nvmlInit_v2`, index `0`) to collect GPU/memory utilization, temperature, power draw, graphics/memory clocks, P-state, VRAM totals, and per-PID graphics/compute VRAM usage (`nvmlDeviceGetGraphicsRunningProcesses_v3` / `nvmlDeviceGetComputeRunningProcesses_v3`). When NVML returns `NVML_VALUE_NOT_AVAILABLE` (`~0ULL`) on WDDM or reports VRAM >= `200 MB` with an empty process map, it falls back to a persistent user-mode PDH query on `\GPU Process Memory(*)\Dedicated Usage` filtered by the NVIDIA DXGI adapter LUID (`VendorId == 0x10DE`, lowercase `luid_0x<8hex>_0x<8hex>`), ignoring system PIDs (`pid <= 4`) and cleaned up in `~NvmlTelemetry()`. `nvmlDeviceGetName` is resolved once during initialization and cached for `snap.gpu_name`. If `nvml.dll` is absent (iGPU-only systems), `nvml_available` cleanly defaults to `false`. On NVIDIA-only desktops without an iGPU, `select_igpu_adapter()` in `main_ui.cpp` falls back to `D3D_DRIVER_TYPE_WARP` so the Dashboard never consumes dGPU VRAM.
- **Sleep / Hibernate Wake Clamp:** `main_daemon.cpp` clamps per-tick `elapsed_mins <= 0.25` in `telemetry_loop()` so waking from sleep never inflates `AppProfiler` active time.
- **Event-Driven Flip-Model DX11 UI (`src/ui/`):** `create_device_d3d()` selects the iGPU adapter (`VendorId != 0x10DE`) and prefers `DXGI_SWAP_EFFECT_FLIP_DISCARD` (`IDXGIFactory2::CreateSwapChainForHwnd`, with fallback to `DXGI_SWAP_EFFECT_DISCARD`) with **VSync (`Present(1, 0)`)** for tear-free 60 FPS interaction. When idle (`> 1.5 s` without input or active tasks), the render loop sleeps on `MsgWaitForMultipleObjects(..., QS_ALLINPUT)` (`< 0.5%` CPU) and wakes in `< 1 ms` on input or `WM_APP` snapshot notification. `UiState` publishes immutable `std::shared_ptr<const UiSnapshotData>` for **zero-copy** reads on the render thread, and `wait_first_snapshot()` delays `ShowWindow()` until live data and the optimized Vietnamese font atlas are ready (no blank flash or `[OFFLINE]` blink).
- **Mini Bar Persistence & Fullscreen Auto-Hide:** `RulesConfig` persists `hud_dock_edge` (`"top"|"bottom"|"left"|"right"`), `hud_pos_x`, and `hud_pos_y` in gitignored `config/rules.local.json`. `TrayAndHud` caches DPI-scoped `HFONT` objects, dirty-checks telemetry before `InvalidateRect`, handles 4-edge auto-rotation (horizontal ↔ vertical), `WM_DISPLAYCHANGE` / `WM_DPICHANGED` re-clamping, and auto-hide for both Exclusive and Borderless Fullscreen (`is_exclusive_fullscreen || is_fullscreen`).
- **Targeted Memory Trimming (No Thrashing):** Periodic `EmptyWorkingSet()` loops every 20 s in the daemon and immediate post-Frame-1 UI trimming are intentionally forbidden. Working-set trimming runs only at meaningful idle transitions (once after daemon startup stabilizes, on Mini Bar hide, on entering `SELF_SHED`, after storage scan completion/cancel, and on UI minimize or prolonged unfocus).

---

## 2. Named Pipe IPC Protocol

- **Pipe Name:** `\\.\pipe\ControlLocalIPC`
- **Transport:** **Persistent Keep-Alive Overlapped Named Pipe** — `IpcServer` serves multiple sequential requests on a single connection while honoring `stop_event_` for clean shutdown; `IpcClient` reuses its open `HANDLE` across calls (automatically reconnecting once on disconnect), keeping round-trip latency low with minimal thread/handle churn.
- **Framing:** `[uint32_t length_le][UTF-8 JSON payload]`
- **Frame Bounds:** `1 <= length_le <= 524,288` bytes (512 KB hard cap)
- **Request Shape:** `{"cmd": "<name>", "payload": { ... }}`
- **Response Shape:** `{"ok": bool, "error": string, "data": { ... }}`

### Command Table

| Command | Purpose |
|---|---|
| `get_snapshot` | Returns compact 1 Hz telemetry, mode, ML decision, pending proposals, and recent audit summary |
| `execute_action` | Submits an `ActionRequest` through `SafetyGuard` -> `ControllerRegistry` |
| `set_mode` | Switches `OperatingMode` (`auto`, `gaming`, `ai_coding`, `eco`, `manual_pause`) |
| `approve_proposal` | Executes a queued Tier-2 `PendingProposal` by `proposal_id` |
| `reject_proposal` | Dismisses a queued Tier-2 proposal |
| `rollback_action` | Reverses an audited action via its `rollback_token` |
| `pin_app` / `unpin_app` | Marks/unmarks an executable as `user_pinned` |
| `toggle_hud` | Shows/hides the Mini Hardware Bar (`Ctrl+Alt+H`) |
| `set_hud_dock` | Pins the Mini Hardware Bar to `"top" \| "bottom" \| "left" \| "right"` via `TrayAndHud::set_dock_edge()` and persists to `config/rules.local.json` |
| `retrain_ml` | Launches offline GBDT retraining (`tools/train_gatekeeper.py`) |
| `update_rules` | Deep non-null partial JSON merge into runtime thresholds with `clamp_rules_bounds` (`poll_interval_normal_ms >= 250`, AI emergency RAM bounds) and atomic persist to `config/rules.local.json` |
| `calibrate_rules` | Re-calibrates RAM/VRAM thresholds from host hardware (`70%` warn / `88%` critical) and saves to `config/rules.local.json` |
| `query_extras` | Queries GPU prefs, HKCU startup apps, allowlisted services, AI profiles, and task status |
| `save_ai_profiles` | Deep non-null merge (preserving `classifier` when omitted) and saves user Local AI & extension profiles to gitignored `config/ai_profiles.local.json` |
| `trigger_ai_classify` | Runs the on-demand classifier for ambiguous running processes |
| `storage_scan_start` | Starts an async background storage scan (`quick_junk`, `large_files`, `duplicates`, `custom_folder`, `admin_deep_scan`) |
| `storage_search` | Runs fast file search (multi-token, glob, `ext:`, size/age filters, optional read-only admin MFT) |
| `storage_scan_status` | Polls scan/search progress, bounded candidates (`<= 200`), and duplicate groups (`<= 50`) |
| `storage_scan_cancel` | Immediately cancels an active scan and trims daemon working set |
| `storage_ai_analyze` | **Manual only:** sends top `<= 20` ambiguous storage candidates to the configured tool-calling GGUF model |
| `set_autostart` | Enables or disables the `HKCU\...\Run` `ControlLocalDaemon` auto-start entry |
| `install_elevated_task` | Triggers the 1-time UAC registration for the `ControlLocalElevated` Scheduled Task (`ControlLocal.exe --install-task`) |
| `open_permissions_dialog` | Re-opens the First-Run Setup & Permissions Dialog |
| `uninstall_app` | Launches `ControlLocal.exe --uninstall` (optional `purge_data`) to cleanly remove processes, autostart, GPU pref, and optional task/data |
| `toggle_fps_overlay` | Manually toggles the Gaming OSD on/off (manual override cleared on the next game-state transition) |
| `update_osd_config` | Deep non-null merge into `RulesConfig::osd` (`OsdConfig` / `OsdMetricsConfig`), persists to `config/rules.local.json`, and updates the live OSD immediately |
| `preview_osd` | Enables 30-second live preview mode using synthetic FPS samples (incl. `low_01pct_fps`) alongside real CPU/GPU/RAM telemetry |
| `reset_fps_stats` | Resets session Average FPS, 1% Low FPS, and 0.1% Low FPS counters in `FpsMetricsEngine` |
| `toggle_fps_drag_unlock` | Toggles drag-unlock mode on `FpsOverlay` to reposition the OSD and save `custom_x`/`custom_y` |

`get_snapshot` also exposes `fps_osd_visible`, `fps_osd_preview`, and `fps_osd_drag_unlocked`, alongside `TelemetrySnapshot::fps` (`FpsTelemetry`), plus the v1.5.1 AI isolation and contention fields: `ai_managed_running`, `ai_external_running`, `ai_vram_mb`, `non_ai_vram_mb`, and `non_ai_gpu_contending`.

---

## 3. `IHwController` Registry & 8 Controllers

All actions route through `ControllerRegistry` (`src/controllers/controller_registry.hpp`). Each controller implements `id()`, `supported_actions()`, `execute(req)`, and `rollback(token)`.

| # | Controller ID | File | Key Actions |
|---|---|---|---|
| 1 | `gpu` | `gpu_routing_ctrl.cpp` | `set_gpu_pref`, `scan_game_dir`, `list_gpu_prefs` |
| 2 | `local_ai` | `local_ai_ctrl.cpp` | `start_profile`, `stop_ai` (managed only by default; `force_all: true` requires `origin == "user"`), `status`, `list_profiles` |
| 3 | `memory` | `memory_ctrl.cpp` | `trim_process`, `trim_background_apps` (skips `is_local_ai_process`), `purge_standby` |
| 4 | `power` | `power_ctrl.cpp` | `set_plan`, `set_transparency` |
| 5 | `service` | `service_ctrl.cpp` | `start_service`, `stop_service`, `query_services` (allowlisted only) |
| 6 | `bg_apps` | `background_ctrl.cpp` | `set_eco_qos`, `pause_bg_group` (skips `is_local_ai_process`), `restore_bg_group`, `set_bg_policy`, `list_startup_apps`, `toggle_startup_app`, `kill_process` |
| 7 | `thermal` | `thermal_ctrl.cpp` | `check_thermal`, `thermal_protect` (calls `stop_managed_local_ai` only, never global kills) |
| 8 | `storage` | `storage_ctrl.cpp` | `delete_paths` (`origin == "user"` only, Recycle Bin default / confirmed Permanent Delete), `open_in_explorer` |

---

## 4. `SafetyGuard` 3-Tier Security Model

`SafetyGuard` (`src/daemon/safety_guard.hpp`) sits in front of every action execution:

- **Tier 0 (`Tier0Auto`):** Safe, non-destructive actions (queries, working-set trim, EcoQoS, power plan, transparency).
- **Tier 1 (`Tier1AutoNotify`):** Reversible or user-visible changes (standby purge, start/stop Local AI, pause/restore background group, thermal alert).
- **Tier 2 (`Tier2RequireApproval`):** Sensitive changes requiring explicit user confirmation (GPU preference change, background policy change, startup toggle, process kill, `storage/delete_paths`).
- **Blocked (`Blocked`):** Unconditionally rejected.

### Immutable Protections
1. **Process & Anti-Cheat Deny-Lists:** System critical binaries and Anti-Cheat engines (`vgc.exe`, `vgtray.exe`, `EasyAntiCheat.exe`, `EasyAntiCheat_EOS.exe`, `BEService.exe`, `SGuard64.exe`, `SGuardSvc64.exe`, prefix `ACE-Guard*`) can never be killed, trimmed, or mutated.
2. **Foreground, `user_pinned`, Classifier & Local AI Working-Set Protection:** The active foreground app and any app marked `user_pinned` are exempt from automated changes. `SafetyGuard::is_protected_process(..., for_kill=false)` protects Local AI processes (`llama-server.exe`, `litellm.exe`, `ollama.exe`, `ollama_llama_server.exe`, and managed profile PIDs) and the internal classifier PID (`is_internal_classifier_pid`) from `EmptyWorkingSet()` and EcoQoS so LLM/MoE weights remain resident in RAM. `evaluate_tier` validates targets with strict all-digit `parse_strict_pid`, rejects malformed non-`.exe` `kill_process` strings, and unconditionally blocks non-user `bg_apps/kill_process` on Local AI, the internal classifier, and `user_pinned` apps.
3. **`ManualPause` & `AiCoding` Modes:** `ManualPause` halts all automated interventions while keeping telemetry and manual user controls available. `OperatingMode::AiCoding` (`AI Work`) blocks automatic `SELF_SHED` kills for RAM/GPU/game while still trimming non-AI background apps and issuing tray warnings; opt-in `thermal_auto_stop_ai` remains handled separately by `thermal_protect` for managed AI only.
4. **Storage Path Deny-List (`is_path_safe_to_delete`):** Canonicalizes paths (`GetFullPathNameW`), dynamically resolves `%WINDIR%` / `%SystemDrive%`, and rejects empty strings, drive roots (`C:\`, `D:\`), UNC/device paths, `..` traversal, and symlinks/reparse points (`FILE_ATTRIBUTE_REPARSE_POINT`). Blocks:
   - System & app install directories: `%WINDIR%` (except inside `%WINDIR%\Temp`), `Program Files`, `Program Files (x86)`, `ProgramData`, `Recovery`, `Boot`, `MSOCache`, `PerfLogs`, `$Recycle.Bin`, `System Volume Information`, `%LOCALAPPDATA%\Programs`, `%LOCALAPPDATA%\Packages`, `%LOCALAPPDATA%\Microsoft\WindowsApps`.
   - Security & credential stores: `%APPDATA%\Microsoft\Protect` (DPAPI keys), `%APPDATA%\Microsoft\Credentials`, `%LOCALAPPDATA%\Microsoft\Credentials`, `%LOCALAPPDATA%\Microsoft\Vault`, `%APPDATA%\Microsoft\Windows\Start Menu`, `.ssh`, `.gnupg`, `.aws`, `.git`, `.kube`, `.docker`, and `.env` files.
   - Top-level personal roots (blocks deleting the root itself while allowing specific inner files): `%USERPROFILE%`, `Desktop`, `Documents`, `Downloads`, `Pictures`, `Videos`, `Music`, `AppData`, `AppData\Local`, `AppData\Roaming`, `OneDrive`.
   - System/VM files & active binaries: `hiberfil.sys`, `pagefile.sys`, `swapfile.sys`, `bootmgr`, `ntuser.dat*`, `usrclass.dat*`, `desktop.ini`, virtual disk images (`.vhdx`, `.vhd`, `.vmdk`, `.vdi`), system binaries in OS paths, Control Local's own folder, running `.exe` binaries (checked via `CreateToolhelp32Snapshot` when target ends in `.exe`), and `user_pinned` app paths.
5. **User-Only Deletion Gate:** `storage/delete_paths` is unconditionally `Blocked` if `origin != "user"`. Permanent deletion additionally requires `permanent == true && confirm_permanent == true`.
6. **Audit & Rollback:** Every action is appended to `logs/audit.jsonl` (serialized via a dedicated `audit_io_mtx_`) with timestamp, origin, tier, reason, result, and optional `rollback_token`.

---

## 5. Tiny-ML 16-Feature GBDT Engine

`TinyGatekeeper` (`src/daemon/tiny_ml.hpp`) runs a compact pure-C++ Gradient Boosted Decision Tree loaded from `config/gatekeeper_model.json` (< 1 ms inference, zero Python runtime):

- **4 Output Classes:** `IDLE_NOOP`, `RULE_ACTION`, `WAKE_AI_CLASSIFY`, `SELF_SHED`.
- **16 Input Features (`f0..f15`):**
  - `f0` `cpu_pct`, `f1` `ram_used_pct`, `f2` `ram_free_gb`, `f3` `ram_delta_30s_gb`
  - `f4` `rtx_vram_used_mb`, `f5` `rtx_vram_free_mb`, `f6` effective non-AI contending `rtx_gpu_util_pct` (`0.0` when `ai_running && !non_ai_gpu_contending`), `f7` `rtx_temp_c`
  - `f8` `is_fullscreen`, `f9` `fg_app_class`, `f10` `unknown_heavy_count` (excludes `is_local_ai_process`), `f11` `ai_running`
  - `f12` `ai_idle_mins` (managed PIDs only), `f13` `on_battery`, `f14` `bg_heavy_ram_gb` (excludes `is_local_ai_process`), `f15` `manual_pause_mode`
- **Configuration Override Pattern:** `load_rules_config()` reads gitignored `config/rules.local.json` if present (falling back to tracked template `config/rules.json`), and `save_rules_config()` writes atomically to `config/rules.local.json`. The tracked `config/rules.json` remains hardware-generic (`ram_is_flex_dual: false`, `ram_dual_channel_limit_gb: 0.0`, `ai_emergency_ram_free_gb: 0.8`, `ai_emergency_ram_sustain_sec: 5`); per-machine overrides such as Flex Dual RAM limits belong exclusively in gitignored `config/rules.local.json`. First-run auto-calibration executes once when `auto_calibrated == false`.
- **Hardware-Adaptive Retraining:** `tools/train_gatekeeper.py` auto-detects host physical RAM and VRAM (with optional `--ram-gb <float>` and `--vram-mb <float>` CLI overrides) to scale oracle policy boundaries (`RAM_WARN_FREE_GB = 0.30 * ram`, `RAM_CRIT_FREE_GB = min(clamp(0.08 * ram, 1.2, 2.5), max(1.0, 0.12 * ram - 0.5))`, `AI_EMERGENCY_RAM_FREE_GB = 0.8`) and the **24-case Safety Regression Suite** dynamically (including `gpu_contending_with_ai_shed`, `ai_infer_heavy_ram_no_shed`, `ai_infer_ram_pressure_with_bg_rule`, `ai_emergency_oom_shed`, `high_free_ram_bg_apps_idle`, `mid_free_ram_above_warn_idle`, `ai_high_free_ram_bg_idle`, and `non_fs_high_gpu_no_ai_idle`). `oracle_label()` never emits `RULE_ACTION` for RAM/background pressure when `ram_free >= RAM_WARN_FREE_GB`. Both numpy and `--pure-python` backends must pass 24/24. Metadata (`calibrated_ram_gb` / `calibrated_vram_mb`) is stored inside `config/gatekeeper_model.json`.
- **Telemetry Logging:** 5 MB rotating CSV (`data/telemetry.csv`), restricted strictly to `OperatingMode::Auto` so manual/gaming/AI Work sessions do not poison retraining data. High-confidence Gold Labels (`weight = 5.0`) are written strictly on valid `reject_proposal` and rollback of `tiny_ml`/`spark_ai` actions (never on `set_mode` or `approve_proposal`).
- **Safety Regression Suite:** `tests/test_safety_guard.cpp` verifies core SafetyGuard and Local AI protection invariants (`for_kill=false` and `is_local_ai_process`).

---

## 6. On-Demand Local AI Bridge

`AiBridge` (`src/daemon/ai_bridge.hpp`) spawns the configured local `llama-server.exe` only when explicitly needed:

- **Pre-Flight Checks & Strict Readiness:** Before spawning `llama-server.exe`, `AiBridge` skips launch if Local AI is already active, free VRAM is `< 1500 MB` (including in `analyze_storage_candidates`), or `127.0.0.1:<port>` is already bound/excluded (Winsock bind probe checking `WSAEADDRINUSE` and `WSAEACCES`). During startup, `wait_server_ready()` exits immediately if the child process handle terminates early and parses `/health` strictly as JSON requiring `status == "ok"`. While `ai_bridge->is_busy()`, the daemon masks `f6 = 0.0`, gates `gpu_high_since_ms`/`ml_shed_raw` on `!ai_gpu_active || non_ai_gpu_contending`, and skips passive `data/telemetry.csv` logging.
- **Process Containment & Classifier PID Protection:** Launched inside a Windows Job Object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, with strict error checks on `AssignProcessToJobObject` and `ResumeThread`. `JobGuard` registers the classifier PID (port `8089`) via `register_internal_classifier_pid(pi.dwProcessId)` (queried via `is_internal_classifier_pid(pid)`) and clears it to `0` after termination completes, ensuring `stop_ai` (even with `force_all: true`) and `SafetyGuard` never kill or trim the internal classifier. Once the single classification/advice request finishes (or on error/timeout/cancel), the server is terminated immediately -> **0 MiB retained VRAM**.
- **Strict GBNF Grammars:**
  - `config/tool_grammar.gbnf`: constrains process classification and action proposals.
  - `config/storage_grammar.gbnf`: constrains storage advice to `{"items": [{"id", "risk": "safe"|"review"|"keep", "reason_short", "confidence"}]}`.
- **Model Guidance:** Tested with **Spark-X 2.6 4B**. Any compact **3B–8B tool-calling / JSON-instruction** GGUF model is recommended over pure coding models.

---

## 7. Storage Scanner & Fast File Search Design

`StorageScanner` (`src/daemon/storage_scanner.hpp`) enforces strict memory and disk budgets:

- **Zero Persistent Disk Index:** Nothing is written to SSD/HDD as a background search database.
- **Parallel Walker & Scope Isolation:** Up to 4 worker threads using `FindFirstFileExW` (`FindExInfoBasic | FIND_FIRST_EX_LARGE_FETCH`) at `THREAD_PRIORITY_BELOW_NORMAL` / `THREAD_MODE_BACKGROUND_BEGIN`.
  - `should_prune_dir_w()` (search / custom folder): skips reparse points, `$Recycle.Bin`, `System Volume Information`, `.git`, `Windows\WinSxS`, `Windows\System32`, `Windows\SysWOW64`, `Windows\Installer`, `Windows\servicing`, and `Windows\SystemApps`.
  - `should_prune_user_cleanup_dir_w()` (default `large_files` & `duplicates`): additionally prunes `Windows`, `Program Files`, `Program Files (x86)`, `ProgramData`, `Recovery`, `Boot`, `MSOCache`, `AppData`, `node_modules`, `.venv`, `venv`, `__pycache__`, `.gradle`, `.cargo`, `.rustup`, `.m2`, `steamapps`, `Epic Games`, `Riot Games`, `Ubisoft Game Launcher`, `EA Games`, and `Battle.net`.
  - `is_system_or_app_binary_ext_w()` excludes `.dll`, `.exe`, `.sys`, `.drv`, `.ocx`, `.cpl`, `.mui`, `.cat`, `.msi`, `.msp`, `.pak`, `.ucas`, `.utoc`, `.vpk`, `.vhdx`, `.vhd`, `.vmdk`, `.vdi`, `.dat`, `.db`, `.sqlite`, `.sqlite3`, `.ldb`, `.lib`, `.obj`, `.pdb`, and `.winmd` from default duplicate scans.
- **Verified Junk Registry (`quick_junk`):**
  - `safe` (100% deterministic allowlist): `Temp > 24h` (`%TEMP%`, `%WINDIR%\Temp`, `%LOCALAPPDATA%\Temp`, deduplicated, using `min_age_hours = 24` and a zero-overhead `is_file_locked_in_use()` probe so active files are skipped and excluded from `reclaimable_bytes`), `CrashDumps`, `WER\ReportArchive|ReportQueue` (`>24h`), multi-profile Chromium (`Default`, `Profile *`) `Cache\Cache_Data` / `Code Cache`, Firefox `cache2\entries`, Discord / VS Code `Cache\Cache_Data` & `CachedData`, and `pip` / `npm` / `NuGet` / `Yarn` caches.
  - `review` (never auto-selected by `[Chọn mục An toàn]`): `D3DSCache`, `NVIDIA\DXCache|GLCache`, `.gradle\caches`, and old Downloads installers/archives (`>= 30 days`, `>= 5 MB`, matched via `is_installer_or_archive_ext_w()`).
  - Explicitly excluded from `quick_junk`: `%USERPROFILE%\.cache`, `%LOCALAPPDATA%\pnpm\store`, and `%WINDIR%\SoftwareDistribution\Download`.
- **AI Anti-Hallucination Cap (`apply_ai_advice`):** The deterministic C++ allowlist is the sole authority for `risk == "safe"`. Local AI may populate explanations or downgrade `review -> keep`, but can never promote a non-`safe` candidate to `safe` (annotated with `[Gợi ý AI: có thể dọn]` while remaining `review`).
- **Bounded Heaps:** Results are capped via bounded min-heaps (`<= 200` candidates, `<= 50` duplicate groups) for `< 4 MB` peak RAM regardless of drive size.
- **Fast Search Matcher:** Supports space-separated multi-token AND, iterative wildcard globs (`*`, `?`), inline filters (`ext:`, `>size`, `<size`, `>days`), 64-bit ASCII presence bitmask pre-filtering, and exact/prefix/word-boundary/substring ranking.
- **Ephemeral Session Cache:** Optional in-RAM cache strictly capped at **`<= 8 MB`** and **`<= 30s` TTL**; auto-purged on idle/cancel with `EmptyWorkingSet`.
- **3-Stage Exact Duplicate Engine & Deterministic Keeper Ranking:**
  1. Group by exact `uint64_t` file size (unique sizes discarded with 0 disk reads).
  2. Partial 64-bit FNV-1a hash of the first 16 KB + last 16 KB (max 32 KB read per candidate).
  3. Streaming full **SHA-256 via Windows CNG (`bcrypt.dll`)** using `FILE_FLAG_SEQUENTIAL_SCAN` and a single reusable 256 KB buffer.
  4. Sorts each duplicate group deterministically so `paths[0]` (`[Giữ]`) favors primary user folders (`Documents`, `Pictures`, `Videos`, `Music`, `Desktop`) over `Downloads`/`Temp`, non-copy filenames (without `" (1)"`, `" - Copy"`, `"_copy"`), older timestamps, and shorter paths.
- **Read-Only Admin Deep Scan (`ControlLocal.exe --elevated`):**
  - **Filename Search:** Opens volume `\\.\<Drive>:` with `GENERIC_READ` and enumerates NTFS MFT via `FSCTL_ENUM_USN_DATA` (with fallback to elevated `FindFirstFileExW` on non-NTFS volumes). Calls `GetFileAttributesExW` only on the top `<= 200` matched paths.
  - **Size / Junk / Large Scan:** Uses elevated parallel `FindFirstFileExW` because `WIN32_FIND_DATAW` returns size and timestamp in one batched syscall.
  - Writes compact JSON (`< 128 KB`) matching the request `nonce` and exits immediately.

---

## 8. Gaming OSD & Anti-Cheat-Safe ETW FPS Subsystem (v1.4.1)

The Gaming OSD runs entirely inside `ControlLocal.exe --daemon` with zero DirectX/Vulkan hooking, zero DLL injection, zero `d3d11.dll` dependency, and **0 MiB dGPU VRAM**.

### Components
- **`FpsMetricsEngine` (`src/daemon/fps_metrics.hpp/.cpp`):** Pure C++20 engine with zero heap allocations on `on_present()`:
  - Source priority deduplication per PID (`DXGI > D3D9 > DxgKrnl` within a 2 s window).
  - Filters invalid frame deltas `< 0.1 ms` and pause/alt-tab gaps `> 2000 ms`, ignoring self and shell processes.
  - Computes QPC-based rolling `500 ms` instant FPS, `150 ms` EMA-smoothed display frametime, session `avg_fps`, `1% Low FPS`, and **`0.1% Low FPS` (`low_01pct_fps`)** via shared `compute_low_pct_fps_locked(min_frames, divisor)` using `std::nth_element` over up to `2000` frames (`>= 50` frames, `k = max(1, N / 1000)` -> `1000.0 / mean_slowest_01pct_ms`).
  - Builds `96` peak-preserving `50 ms` graph buckets (`graph_frametimes_ms` / `graph_fps`) so micro-stutter spikes are not averaged out.
  - Automatically clears active state after `3 s` with no presents.
- **`GameActivityDetector` (`src/daemon/fps_metrics.hpp/.cpp`):** Pure C++20 state machine with process-exit detection and hysteresis:
  - Empty `fg_name` (Desktop/Taskbar) is never treated as a game.
  - Expanded `kExcludedNonGameStems` (52 stems including `steam`, `steamwebhelper`, `epicgameslauncher`, `riotclientux`, `riotclientservices`, `battle.net`, `ubisoftconnect`, `eadesktop`, `goggalaxy`, `antigravity`, browsers, IDEs, chat apps, and utilities) prevents non-games from triggering Gaming OSD even in fullscreen.
  - `real_3d_signal` requires `profile_game || nvml_3d || high_perf_fs || igpu_fs || in.etw_fg_active`. `OperatingMode::Gaming` provides instant `0 ms` entry only when `raw_match` is true and never locks desktop or launchers as a game.
  - Tracks `tracked_game_pid_` (exposed via `tracked_game_pid()`) while `in_game_ && raw_match && in.fg_pid != 0`.
  - Inputs include `GameDetectInput::tracked_game_alive` and `GameDetectInput::exit_sustain_ms` (from `osd.exit_delay_sec * 1000`, clamped `1000..8000 ms`, default `3000 ms`).
  - Exit behavior: if `tracked_game_pid_ != 0 && !in.tracked_game_alive && !raw_match`, clears `in_game_` immediately (`0 ms`) and sets `last_update_exited_process() == true`. If the game process is still alive (Alt-Tab), waits `exit_sustain_ms` before exiting back to the desktop Mini Hardware Bar.
- **`FpsEtwMonitor` (`src/daemon/fps_etw.hpp/.cpp`):** Real-time ETW consumer (`ControlLocalFpsEtw`, `ClientContext = 1` QPC, `64 KB` buffers):
  - Applies kernel-side `EVENT_FILTER_TYPE_EVENT_ID` filtering via `EnableTraceEx2` on `Microsoft-Windows-DXGI` (Event IDs `{42, 55}`, skipping `DXGI_PRESENT_TEST` flag `0x1`), `Microsoft-Windows-D3D9` (`{1}`), and `Microsoft-Windows-DxgKrnl` (`{184}`).
  - Zero TDH parsing and zero heap allocations in the hot-path callback.
  - Stopped completely when idle at the desktop (`~0.03%` daemon CPU).
  - Permission model: `--install-task` and `scripts/install_elevated_task.ps1` add the current user SID to the local `Performance Log Users` group (`S-1-5-32-559`) best-effort via `LookupAccountSidW` + `NetLocalGroupAddMembers`. If `StartTraceW` returns `ERROR_ACCESS_DENIED` in the same login session, `FpsEtwMonitor` falls back asynchronously to allowlisted `ControlLocalElevated` commands (`fps-etw-start` / `fps-etw-stop`), which call `EventAccessControl` (`WMIGUID_QUERY | TRACELOG_ACCESS_REALTIME | TRACELOG_REGISTER_GUIDS`) and exit in ~50 ms (0 MB retained RAM). Uninstall calls `stop_fps_etw_session_if_running()`.
- **`FpsOverlay` (`src/daemon/fps_overlay.hpp/.cpp`):** Pure Win32 layered window (`ControlLocalFpsHud`, `WS_POPUP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT`):
  - Renders via `UpdateLayeredWindow` using a single cached 32-bit premultiplied ARGB `DIBSection` (plus scratch DIB for zero-halo `ANTIALIASED_QUALITY` drop-shadow text with `R,G,B <= A`), reallocated only when dimensions or DPI change.
  - Zero DWM Acrylic/blur-behind overhead; uses SDF anti-aliased rounded background/border (`show_border`) and Xiaolin Wu anti-aliased frametime/FPS curves with gradient fill, dashed reference lines (`8.3 / 16.7 ms` or `60 / 120 FPS`), and configurable height (`graph_height_px`: `24 | 34 | 48`).
  - Shared `build_gpu_line`, `build_cpu_line`, and `build_sys_line` formatters feed all **4 auto-fit layouts**: `card`, `msi` (2-column aligned vertical table omitting empty rows), `strip`, and `minimal` (0% background).
  - **4 color themes:** `modern`, `msi_classic` (RTSS-style orange labels + yellow/green values), `neon` (cyan/purple/emerald), and `mono`.
  - Applies `scale_pct` (`85..140` -> `effective_dpi = MulDiv(dpi, scale_pct, 100)`) and dynamic timer interval from `refresh_hz` (`2 -> 500 ms`, `4 -> 250 ms`, `8 -> 125 ms`) with `PaintKey` dirty-checking (`low01_int`, battery fields, and `time_minute` only when `show_time` is enabled).
  - Drag-unlock mode temporarily removes `WS_EX_TRANSPARENT`, displays a move hint border, persists `custom_x` / `custom_y` on `WM_LBUTTONUP`, and re-locks click-through.
  - Live preview mode (30s) renders synthetic FPS data (`144 FPS`, `6.9 ms`, `AVG 138`, `1% 112`, `0.1% 94`, `[PREVIEW]`) alongside live real CPU/GPU/RAM metrics.

### Auto-Morph Coordination & `SELF_SHED` Fast Wake
`main_daemon.cpp` coordinates `FpsMetricsEngine`, `GameActivityDetector`, `FpsEtwMonitor`, and `FpsOverlay` (owned by `TrayAndHud` on the Win32 message-loop thread):
- **`SELF_SHED` 1s wake check:** while `telemetry_loop()` sleeps for `5000 ms` during `SELF_SHED`, it performs a lightweight check every `1000 ms` (`!win::is_process_running(sleep_tracked_pid)` and `GetForegroundWindow` PID change) and breaks sleep early so the classic Mini Bar restores in `< 1s` when a game closes.
- **`compute_osd_flags_locked` & manual toggle:** `suppress_mini_bar = vis && !prev && last_game_detected && cfg.rules.osd.hide_mini_bar_in_game` ensures manually toggling the OSD on the desktop never hides the Mini Bar. Turning the OSD off while `!last_game_detected` clears `fps_manual_override_set` to restore auto mode immediately.
- **Z-order restoration:** when `TrayAndHud::apply_hud_visibility()` transitions hidden -> visible, it re-clamps via `apply_dock_geometry()`, re-asserts `HWND_TOPMOST` with `SWP_SHOWWINDOW | SWP_NOACTIVATE`, and invalidates the window.
- **`auto_reset_gaming_mode_on_exit`:** when `game_detector.last_update_exited_process()` is true and `active_mode == OperatingMode::Gaming`, the daemon automatically calls `set_mode(OperatingMode::Auto)`.
- **Thread-safe docking:** `TrayAndHud::set_dock_edge()` posts `kMsgSetDockEdge` (`WM_APP + 4`) to apply edge changes from IPC safely on the tray thread.

### Configuration Schema (`RulesConfig::osd`)
Persisted in gitignored `config/rules.local.json` (template defaults in `config/rules.json`):
- `OsdConfig`: `enabled` (`true`), `auto_switch_on_game` (`true`), `hide_mini_bar_in_game` (`true`), `auto_reset_gaming_mode_on_exit` (`false`), `exit_delay_sec` (`3`, range `1..8`), `layout` (`"card"|"msi"|"strip"|"minimal"`), `corner` (`"top_left"|"top_right"|"bottom_left"|"bottom_right"|"custom"`), `custom_x` (`-1`), `custom_y` (`-1`), `opacity_pct` (`72`, range `0..90`), `show_border` (`true`), `scale_pct` (`100`, range `85..140`), `refresh_hz` (`4`, `2|4|8`), `graph_height_px` (`34`, `24|34|48`), `theme` (`"modern"|"msi_classic"|"neon"|"mono"`), `graph_mode` (`"frametime"|"fps"`), `metrics` (`OsdMetricsConfig`).
- `OsdMetricsConfig`: FPS defaults on (`show_fps`, `show_frametime`, `show_avg_fps`, `show_low_1pct`, `show_graph`, `show_api_and_app`); optional toggles default off (`show_low_01pct`, `show_gpu_util`, `show_gpu_temp`, `show_gpu_vram`, `show_gpu_power`, `show_gpu_clock`, `show_cpu_util`, `show_cpu_temp`, `show_cpu_clock`, `show_ram`, `show_battery`, `show_time`). `from_json` maintains backward compatibility for the legacy `show_gpu_power_clock` key.

---

## 9. Modular Settings Hub Architecture (`src/ui/settings/`)

Inside the `Cài đặt` tab (`src/ui/panels/panel_rules_ml.cpp`), Control Local renders a 2-column Settings Hub while keeping strictly 2 top-level tabs (`Cài đặt` and `Duyệt AI & Nhật ký [N]`):

- **`settings_registry.hpp`:** defines `SettingsContext`, `SettingsModule` (`id`, `title`, `subtitle`, `render`), `all_settings_modules()`, and `find_settings_module_index()`.
- **6 independent modules (only the active module renders per frame):**
  - `settings_general.cpp` (`general`: `Hệ thống & Ngưỡng`)
  - `settings_osd.cpp` (`osd`: `Gaming OSD (MSI)`)
  - `settings_minibar.cpp` (`mini_bar`: `Mini Hardware Bar`)
  - `settings_automation.cpp` (`automation`: `Tự động hóa & Tiny-ML`)
  - `settings_permissions.cpp` (`permissions`: `Quyền & Gỡ cài đặt`)
  - `settings_advanced.cpp` (`advanced`: `Nâng cao`)
- **Direct deep-linking:** `src/ui/main_ui.cpp` supports `--tab=osd` / `--tab=fps` / `--section=<id>` on launch and sends `kMsgSwitchTab` (`WM_APP + 11`) when a Dashboard instance is already open (used by the tray item `Mở Cài đặt Gaming OSD (Kiểu MSI)...`).
- **Build wiring:** `CMakeLists.txt` auto-globs `src/ui/settings/*.cpp` via `UI_SETTINGS_SOURCES`.

---

## 10. Local AI Isolation & Contention-Aware SELF_SHED (v1.5.1+)

Version v1.5.1 hardens Local AI lifecycle management, anti-PID-reuse verification, WDDM per-PID VRAM telemetry, and daemon state reliability so heavy inference workloads are never killed or throttled erroneously.

### v1.5.3 Adaptive AI Resource Prep, External Governance & Config Hot-Reload
- **Adaptive 3-level pre-start RAM prep (`memory/prepare_for_ai` & IPC `prepare_for_ai`):** `compute_ai_prep_plan()` (`src/common/types.hpp`) + `estimate_gguf_total_gb()` (`src/common/config.cpp`, summing split `*-NNNNN-of-MMMMM.gguf` shards while rejecting reparse points) compute a safe `target_free_gb` clamped to `[2.0, 0.80 * ram_total_gb]` from (1) explicit `required_ram_gb`, (2) `.gguf` total size minus offloadable free dGPU VRAM (`(vram_free_mb - 512) / 1024`) with 15% KV + 1.5 GB OS headroom, or (3) hardware-relative default. `MemoryController::execute("prepare_for_ai")` runs Level 0 (`skip` when `ram_free >= target + 1.0 GB`), Level 1 (`trim` non-AI/non-protected/non-pinned background working sets), or Level 2 (`deep` adding `purge_standby` only when still short and Elevated Helper is installed, never closing user apps).
- **Zero-boilerplate CLI hook (`src/common/cli_prep.cpp`):** `ControlLocal.exe --prep-ai [--need-ram-gb N] [--model-path PATH] [--mode ...] [--power ...] [--min-mb N] [--no-standby] [--timeout-ms N]` probes daemon reachability (`1.5s`), sends IPC `prepare_for_ai` (guarding `high_perf` against battery), prints one-line JSON, and exits (`0` ok, `2` offline, `1` error) without loading DX11/ImGui DLLs.
- **Auto pre-start prep & broad runtime protection:** `RulesConfig::ai_auto_prep_before_start` (default `true`) invokes `prepare_for_ai` before launching managed `.gguf` profiles in `local_ai_ctrl.cpp`. `kBuiltinAiProcs` protects and attributes WDDM VRAM for `llama-server.exe`, `llama-cli.exe`, `litellm.exe`, `ollama.exe`, `ollama_llama_server.exe`, `koboldcpp*.exe`, `llmster.exe`, and `tabbyapi.exe`.
- **External AI Governance UI & 5s config hot-reload:** Tab 3 (`panel_hardware_ai.cpp`) hides empty `AiProfilesTbl` and expands `GpuPrefsTable` when `ai_configured && profiles.empty() && extensions.empty()`, exposing 1-click `Chuẩn bị RAM` and external AI controls. `main_daemon.cpp` checks `{path, last_write_time}` every 5s via `try_load_ai_profiles_config()` / `try_load_rules_config()` to hot-reload external edits safely (preserving current state on partial/invalid JSON).

### v1.5.2 Optional Local AI UX, State Matrix & Modular Modals
- `config/ai_profiles.json` ships clean (`profiles: []`, `extensions: []`, `classifier.enabled: false`). `AiClassifierConfig::enabled` also defaults to `false` in `src/common/types.hpp` so missing/partial JSON never enables the classifier implicitly.
- State gating via `is_local_ai_configured(cfg, snap)` (true if any of `llama_server_exe`, `classifier.model_path` has non-whitespace characters, `profiles`/`extensions` is non-empty, or `snap.ai_running`) and `is_ai_classifier_ready(cfg)` (true only when `classifier.enabled && has_non_ws(llama_server_exe) && has_non_ws(classifier.model_path)`), synced immediately to the tray via `HudState::ai_configured` (including right after `save_ai_profiles`):
  - **Nothing configured & no external AI running (compact mode):** hides Header `Stop AI` and Tray `Tắt nhanh Local AI`; Tab 1 shows `Nguồn điện` with no AI status line; Tab 3 expands the GPU routing table and collapses Local AI to a 3-button opt-in panel (`+ Thêm Model / Script`, `Quét AI trên máy`, `Nhập JSON`); Tab 4 disables `Phân tích mục lạ bằng AI` with tooltip; Settings collapses `Local AI & Pin` (including `thermal_auto_stop_ai`) and `Đánh thức AI Classifier`; daemon skips automatic `WakeAiClassify` launches and returns `{started: false}` early from classifier IPC commands (`trigger_ai_classify`, `storage_ai_analyze`) without spawning threads or tray notifications (UI keeps those triggers hidden/disabled; direct IPC calls still surface `started == false` as a red toast).
  - **Any AI configured or external AI detected (full mode):** restores Header `Stop AI` and Tray `Tắt nhanh Local AI`; Tab 1 shows `Nguồn & Local AI` (and non-AI dGPU VRAM when `>= 100 MB`); Tab 3 shows the 2-row toolbar, `AiProfilesTbl` (`:port` badge, `[Thiếu file]` lock using `is_regular_file`, compact `Thao tác` row with `Chạy`/`Sửa`/`Nhân bản`/`Xuất`/`Xóa`), and `Dừng cả AI mở ngoài` confirmation flow when external AI runs; Settings expands all Local AI controls.
  - **Classifier ready (subset of full mode):** enables the Tab 3 `Phân loại AI` test bar, unlocks the Tab 4 `Phân tích mục lạ bằng AI` button, and allows daemon auto-wake / classifier IPC calls. Adding chat/code models alone keeps both classifier controls hidden/disabled and suppresses auto-wake notifications.
  - **Returning to compact mode:** deleting all profiles/extensions and clearing `llama_server_exe` and `classifier.model_path` (with no external AI running) collapses the UI and tray menu back immediately.
- `src/ui/panels/local_ai_modals.hpp/.cpp` encapsulates the DPI-scaled Add/Edit/Clone modal (`args[2048]` multiline, `extra_args[1024]`, auto-resized `CompBox` with `CalcTextSize`-based dynamic input widths, 4 presets locked to the entry kind during edit mode, token-boundary flag chips that never truncate mid-flag, live multiline- and quote-aware `parse_port_from_args()`, `is_regular_file` checks, whitespace trimming on save including imported companions, collapsible `working_dir`/`stop_processes`/`cleanup_dirs`/`companions` with companions saved only for `gguf`, ID-based editing with empty-ID fallback), opt-in `Quét AI trên máy` (`PATH`, default Ollama verified via `is_regular_file` with `stop_processes`, trimmed `scan_dir`/`llama_server_exe`, depth `<= 2`, reparse-point safe, regular-file check, no auto-scan of drive roots, secondary-engine deselection with skip toast, secondary GGUF shard filter via `is_secondary_gguf_shard`, non-empty `pretty_stem` for `total >= 2`), ID-based delete confirmation modal, classifier settings modal (free port typing with `[1024, 65535]` save validation and non-empty path warnings), safe full/single JSON Import/Export (preserving existing valid engine/classifier, skipping empty-path entries, suppressing redundant no-change saves/toasts, sanitizing exported single-entry filenames), and COM-initialized/owner-attached `pick_folder_dialog_win()`.
- `flatten_args_whitespace()` converts `\r`/`\n`/tabs into single spaces on save and again before `CreateProcessW` inside `local_ai_ctrl.cpp` and `ai_bridge.cpp`. Both `local_ai_ctrl.cpp` and `ai_bridge.cpp` trim `llama_server_exe`, `model_path` (plus `script_path`, `working_dir`, and companion paths in `local_ai_ctrl.cpp`), validate paths with `std::filesystem::is_regular_file(..., ec)` + `has_non_ws()`, and `launch_companions()` reports skipped/failed companion counts in the `start_profile` status message. `ui_state.hpp` coordinates all `save_ai_profiles` mutations through `enqueue_ai_profiles_update()` with `has_ai_profiles_loaded_` (preventing empty startup defaults from wiping `config/ai_profiles.local.json`, with `1000 ms` `query_extras` retry on failure) and a leak-safe `pending_ai_saves_` guard so rapid double-clicks, multi-row checkbox toggles, blocking file dialogs, and in-flight `query_extras` refreshes never overwrite newer changes with stale snapshots.

### Managed Job-Object Tracking vs External AI
`src/controllers/controller_registry.hpp` and `src/controllers/local_ai_ctrl.cpp` export:
- `is_local_ai_process(pid, exe_or_name)`: true for any managed PID or known Local AI binary (`llama-server.exe`, `llama-cli.exe`, `litellm.exe`, `ollama.exe`, `ollama_llama_server.exe`, `koboldcpp*.exe`, `llmster.exe`, `tabbyapi.exe`, or configured `stop_processes`). Uses a lock-free built-in basename fast-path plus a 250ms TTL cache (`g_live_managed_cache` / `g_live_cache_ms`, invalidated on launch/stop) to avoid repeated `QueryInformationJobObject`/`OpenProcess` syscalls.
- `is_managed_ai_pid(pid)` / `is_managed_ai_running(out_active_model)` / `is_external_ai_running()`.
- `is_internal_classifier_pid(pid)`: protects the internal port-`8089` classifier from all `stop_ai`, `kill_process`, and working-set/EcoQoS paths.
- `stop_managed_local_ai(out_summary)`: stops only PIDs inside the managed Windows Job Object / `g_managed_pids`, returns honest success status (propagated by `thermal_protect`), and closes/resets `g_ai_job = nullptr` after `TerminateJobObject` completes with zero survivors so the next `start_profile` creates a pristine handle.
- `register_internal_classifier_pid(pid)` and `update_configured_ai_stop_names(names)` (kept in sync on `ai_profiles` load/save, filtering forbidden system/self/shell/anti-cheat names).

Lifecycle hardening in `local_ai_ctrl.cpp` and `background_ctrl.cpp`:
- **Serialization & Anti-PID-Reuse:** `g_lifecycle_mtx -> g_ai_mtx` serializes `start_profile`, `stop_ai`, and `stop_managed_local_ai`. `g_managed_pids` tracks `{pid, creation_time}` (`FILETIME`) via `win::query_process_creation_time()` / `win::is_same_process_instance()`; `pause_bg_group` and `kill_process` verify creation time before closing or terminating.
- **Job & Shell Hardening:** `AssignProcessToJobObject` and `ResumeThread` results are checked strictly (terminate + erase on failure). Script launchers invoke explicit `System32` paths for `cmd.exe` and `WindowsPowerShell\v1.0\powershell.exe`.
- **Managed/External Isolation & `force_all`:** `stop_ai` respects `force_all: true` **only** when `req.origin == "user"` (and the Dashboard displays a confirmation modal `Xác nhận dừng tất cả AI`). Forbidden stop names (system deny-list, self, shells/interpreters, anti-cheat) are filtered in `update_configured_ai_stop_names`, `start_profile`, `collect_all_stop_procs`, and `stop_ai(force_all)`. `stop_ai` returns `ok = managed_ok && (force_survivors == 0)`.
- **Safe `clean_dirs`:** runs only after confirming `!is_local_ai_running(nullptr)`, gates every root through `SafetyGuard::is_path_safe_to_delete`, rejects `FILE_ATTRIBUTE_REPARSE_POINT` on roots and children (no symlink/junction traversal), resets `std::error_code` per entry, and collects only active enabled profiles.
- `get_local_ai_idle_mins()` measures CPU time strictly for managed AI PIDs and returns `0.0` when none are running.
- **UI ID Hygiene & VRAM Display:** `slugify_id()` in `panel_hardware_ai.cpp` checks both `profiles` and `extensions` and appends `-2`, `-3`, ... on collision. Inactive status shows `ĐÃ TẮT` (plus non-AI dGPU usage when `>= 100 MB`) and active status breaks down `ai_vram_mb` / `non_ai_vram_mb` / `rtx_vram_used_mb`.

### Non-AI GPU/VRAM Contention & Two-Stage AI OOM Guard
`src/daemon/main_daemon.cpp` publishes fresh `telemetry` and `top_processes` under `state_mtx` before rule/trim/EcoQoS/thermal/shed dispatch, tracks `self_shed_active` as `std::atomic<bool>`, and splits per-PID VRAM (NVML with WDDM PDH fallback) into:
- `ai_vram_mb`: sum of VRAM held by `is_local_ai_process()` PIDs.
- `non_ai_vram_mb`: total VRAM held by non-AI, non-shell processes (telemetry).
- `max_contending_vram_mb` / `fg_non_ai_vram_mb`: excludes `browser`/`coding` categories and common browser/IDE/chat executables (`chrome.exe`, `msedge.exe`, `brave.exe`, `firefox.exe`, `opera.exe`, `vivaldi.exe`, `code.exe`, `cursor.exe`, `antigravity.exe`, `discord.exe`, `telegram.exe`, `zalo.exe`, `slack.exe`, `teams.exe`, `ms-teams.exe`) so idle desktop tabs never falsely trigger contention.
- `non_ai_gpu_contending`: `in_game || (is_fullscreen && fg_app_class == 1) || (fg_app_class == 2 && fg_non_ai_vram_mb >= 512.0) || (max_contending_vram_mb >= 768.0)`.

`SELF_SHED` triggers in `main_daemon.cpp`:
- **Two-stage AI OOM guard (wall-clock):** While `ai_running && ram_free_gb < rules.ai_emergency_ram_free_gb` (default `0.8 GB`), the daemon trims non-AI background apps (30s debounce) and sends a tray warning (60s debounce) before escalating. `ram_shed` uses wall-clock `ai_oom_since_ms` and fires only after `(now - ai_oom_since_ms) >= max(1, rules.ai_emergency_ram_sustain_sec) * 1000LL` (default `5s`). `clamp_rules_bounds` enforces `[0.4, 2.0]` GB and `[2, 30]` s matching UI sliders, monotonic `self_shed_ram_free_gb` (`< ram_total - ram_critical_gb` for `>= 12 GB` RAM; `<=` at the `8 GB` cap of `1.0`), and `poll_interval_normal_ms >= 250`.
- **`gpu_sustained` (wall-clock):** uses wall-clock `gpu_high_since_ms` and counts only when `rtx_gpu_util_pct > self_shed_gpu_util_pct && (!ai_running || non_ai_gpu_contending)`.
- **`ml_shed` (3s sustain gate):** requires `predicted_class == SelfShed && probabilities[3] >= 0.80 && (!ai_running || non_ai_gpu_contending || ram_shed)` sustained for `3s` (`ml_shed_since_ms`). Automatic `WAKE_AI_CLASSIFY` is gated by `!snap.ai_running`.
- **`ManualPause` and `AiCoding` immunity:** blocks automatic RAM/GPU/game `SELF_SHED` and resets sustain timers (`thermal_high_since_ms` reset in `ManualPause`). Opt-in `thermal_auto_stop_ai` still runs via `thermal_protect` for `ai_managed_running` only.
- Inside `SELF_SHED`, `stop_ai` is submitted only when `ai_managed_running == true`.

### Working-Set, EcoQoS & Telemetry Hygiene
- `SafetyGuard::is_protected_process(..., for_kill=false)`, `MemoryController::trim_background_apps`, `BackgroundController::pause_bg_group`, and the daemon `eco_trim` loop skip all `is_local_ai_process()` entries.
- `unknown_heavy_count` and `bg_heavy_ram_gb` exclude all `is_local_ai_process()` entries.
- `TinyGatekeeper::extract_features()` masks `f6 = 0.0` when `ai_running && !non_ai_gpu_contending`.
- Passive `data/telemetry.csv` logging runs only in `OperatingMode::Auto`.
