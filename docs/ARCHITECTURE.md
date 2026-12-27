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
- **NVIDIA NVML Integration & GPU Name Caching:** `telemetry_nvml.cpp` dynamically loads `nvml.dll` (`nvmlInit_v2`, index `0`) to collect GPU/memory utilization, temperature, power draw, graphics/memory clocks, P-state, VRAM totals, and per-PID graphics/compute VRAM usage (`nvmlDeviceGetGraphicsRunningProcesses_v3` / `nvmlDeviceGetComputeRunningProcesses_v3`). `nvmlDeviceGetName` is resolved once during initialization and cached for `snap.gpu_name`. If `nvml.dll` is absent (iGPU-only systems), `nvml_available` cleanly defaults to `false`. On NVIDIA-only desktops without an iGPU, `select_igpu_adapter()` in `main_ui.cpp` falls back to `D3D_DRIVER_TYPE_WARP` so the Dashboard never consumes dGPU VRAM.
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
| `update_rules` | Updates and persists runtime thresholds to gitignored `config/rules.local.json` |
| `calibrate_rules` | Re-calibrates RAM/VRAM thresholds from host hardware (`70%` warn / `88%` critical) and saves to `config/rules.local.json` |
| `query_extras` | Queries GPU prefs, HKCU startup apps, allowlisted services, AI profiles, and task status |
| `save_ai_profiles` | Saves user Local AI & extension profiles to gitignored `config/ai_profiles.local.json` |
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
| `update_osd_config` | Persists `RulesConfig::osd` (`OsdConfig` / `OsdMetricsConfig`) to `config/rules.local.json` and updates the live OSD immediately |
| `preview_osd` | Enables 30-second live preview mode using synthetic FPS samples (incl. `low_01pct_fps`) alongside real CPU/GPU/RAM telemetry |
| `reset_fps_stats` | Resets session Average FPS, 1% Low FPS, and 0.1% Low FPS counters in `FpsMetricsEngine` |
| `toggle_fps_drag_unlock` | Toggles drag-unlock mode on `FpsOverlay` to reposition the OSD and save `custom_x`/`custom_y` |

`get_snapshot` also exposes `fps_osd_visible`, `fps_osd_preview`, and `fps_osd_drag_unlocked`, alongside `TelemetrySnapshot::fps` (`FpsTelemetry`).

---

## 3. `IHwController` Registry & 8 Controllers

All actions route through `ControllerRegistry` (`src/controllers/controller_registry.hpp`). Each controller implements `id()`, `supported_actions()`, `execute(req)`, and `rollback(token)`.

| # | Controller ID | File | Key Actions |
|---|---|---|---|
| 1 | `gpu` | `gpu_routing_ctrl.cpp` | `set_gpu_pref`, `scan_game_dir`, `list_gpu_prefs` |
| 2 | `local_ai` | `local_ai_ctrl.cpp` | `start_profile`, `stop_ai`, `status`, `list_profiles` |
| 3 | `memory` | `memory_ctrl.cpp` | `trim_process`, `trim_background_apps`, `purge_standby` |
| 4 | `power` | `power_ctrl.cpp` | `set_plan`, `set_transparency` |
| 5 | `service` | `service_ctrl.cpp` | `start_service`, `stop_service`, `query_services` (allowlisted only) |
| 6 | `bg_apps` | `background_ctrl.cpp` | `set_eco_qos`, `pause_bg_group`, `restore_bg_group`, `set_bg_policy`, `list_startup_apps`, `toggle_startup_app`, `kill_process` |
| 7 | `thermal` | `thermal_ctrl.cpp` | `check_thermal`, `thermal_protect` |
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
2. **Foreground & `user_pinned` Protection:** The active foreground app and any app marked `user_pinned` are exempt from automated changes.
3. **`ManualPause` Mode:** Halts automated interventions while keeping telemetry and manual user controls available.
4. **Storage Path Deny-List (`is_path_safe_to_delete`):** Canonicalizes paths (`GetFullPathNameW`), dynamically resolves `%WINDIR%` / `%SystemDrive%`, and rejects empty strings, drive roots (`C:\`, `D:\`), UNC/device paths, `..` traversal, and symlinks/reparse points (`FILE_ATTRIBUTE_REPARSE_POINT`). Blocks:
   - System & app install directories: `%WINDIR%` (except inside `%WINDIR%\Temp`), `Program Files`, `Program Files (x86)`, `ProgramData`, `Recovery`, `Boot`, `MSOCache`, `PerfLogs`, `$Recycle.Bin`, `System Volume Information`, `%LOCALAPPDATA%\Programs`, `%LOCALAPPDATA%\Packages`, `%LOCALAPPDATA%\Microsoft\WindowsApps`.
   - Security & credential stores: `%APPDATA%\Microsoft\Protect` (DPAPI keys), `%APPDATA%\Microsoft\Credentials`, `%LOCALAPPDATA%\Microsoft\Credentials`, `%LOCALAPPDATA%\Microsoft\Vault`, `%APPDATA%\Microsoft\Windows\Start Menu`, `.ssh`, `.gnupg`, `.aws`, `.git`, `.kube`, `.docker`, and `.env` files.
   - Top-level personal roots (blocks deleting the root itself while allowing specific inner files): `%USERPROFILE%`, `Desktop`, `Documents`, `Downloads`, `Pictures`, `Videos`, `Music`, `AppData`, `AppData\Local`, `AppData\Roaming`, `OneDrive`.
   - System/VM files & active binaries: `hiberfil.sys`, `pagefile.sys`, `swapfile.sys`, `bootmgr`, `ntuser.dat*`, `usrclass.dat*`, `desktop.ini`, virtual disk images (`.vhdx`, `.vhd`, `.vmdk`, `.vdi`), system binaries in OS paths, Control Local's own folder, running `.exe` binaries (checked via `CreateToolhelp32Snapshot` when target ends in `.exe`), and `user_pinned` app paths.
5. **User-Only Deletion Gate:** `storage/delete_paths` is unconditionally `Blocked` if `origin != "user"`. Permanent deletion additionally requires `permanent == true && confirm_permanent == true`.
6. **Audit & Rollback:** Every action is appended to `logs/audit.jsonl` with timestamp, origin, tier, reason, result, and optional `rollback_token`.

---

## 5. Tiny-ML 16-Feature GBDT Engine

`TinyGatekeeper` (`src/daemon/tiny_ml.hpp`) runs a compact pure-C++ Gradient Boosted Decision Tree loaded from `config/gatekeeper_model.json` (< 1 ms inference, zero Python runtime):

- **4 Output Classes:** `IDLE_NOOP`, `RULE_ACTION`, `WAKE_AI_CLASSIFY`, `SELF_SHED`.
- **16 Input Features (`f0..f15`):**
  - `f0` `cpu_pct`, `f1` `ram_used_pct`, `f2` `ram_free_gb`, `f3` `ram_delta_30s_gb`
  - `f4` `rtx_vram_used_mb`, `f5` `rtx_vram_free_mb`, `f6` `rtx_gpu_util_pct`, `f7` `rtx_temp_c`
  - `f8` `is_fullscreen`, `f9` `fg_app_class`, `f10` `unknown_heavy_count`, `f11` `ai_running`
  - `f12` `ai_idle_mins`, `f13` `on_battery`, `f14` `bg_heavy_ram_gb`, `f15` `manual_pause_mode`
- **Configuration Override Pattern:** `load_rules_config()` reads gitignored `config/rules.local.json` if present (falling back to tracked template `config/rules.json`), and `save_rules_config()` writes atomically to `config/rules.local.json`. First-run auto-calibration executes once when `auto_calibrated == false`.
- **Hardware-Adaptive Retraining:** `tools/train_gatekeeper.py` auto-detects host physical RAM and VRAM (with optional `--ram-gb <float>` and `--vram-mb <float>` CLI overrides) to scale oracle policy boundaries and the 17-case Safety Regression Suite dynamically, storing `calibrated_ram_gb` / `calibrated_vram_mb` metadata inside `config/gatekeeper_model.json`.
- **Telemetry Logging:** 5 MB rotating CSV; user-confirmed corrections are written as Gold Labels (`weight = 5.0`).
- **Safety Regression Suite:** `tests/test_safety_guard.cpp` verifies core SafetyGuard invariants across 17 regression scenarios.

---

## 6. On-Demand Local AI Bridge

`AiBridge` (`src/daemon/ai_bridge.hpp`) spawns the configured local `llama-server.exe` only when explicitly needed:

- **Process Containment:** Launched inside a Windows Job Object with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`. Once the single classification/advice request finishes (or on error/timeout/cancel), the server is terminated immediately -> **0 MiB retained VRAM**.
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
