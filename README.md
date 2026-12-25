# Control Local

**Control Local** is a lightweight, Anti-Cheat-safe native C++20 hardware, process, Local AI, and storage management suite for Windows 11. It runs as a quiet background daemon with a minimal tray icon, an optional Mini Hardware Bar (`Ctrl+Alt+H`), and a GPU-accelerated ImGui dashboard (rendered on the iGPU to keep the dGPU free).

- **License:** [Apache License 2.0](LICENSE)
- **Architecture Reference:** [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- **Developer & Extension Guide:** [docs/DEVELOPER_GUIDE.md](docs/DEVELOPER_GUIDE.md)

---

## Key Features

- **Ultra-Low Footprint:**
  - `cl_daemon.exe` idles around **~6–10 MB RAM** and **0 MiB dGPU VRAM** (headless, zero polling waste).
  - `cl_ui.exe` runs only when you open the Dashboard, rendered on the **Intel/integrated GPU** via DirectX 11 + Dear ImGui, and exits cleanly when closed.
  - `cl_elevated.exe` runs only on demand via a 1-time Scheduled Task and exits immediately (**0 MB retained RAM**).
- **Anti-Cheat Safe by Design:** Zero `PROCESS_VM_READ`/`PROCESS_VM_WRITE`, zero `PROCESS_ALL_ACCESS`, zero Ring-0 drivers (`WinRing0`), zero global hooks (`SetWindowsHook`), and zero `CreateRemoteThread`. Protected system processes and known Anti-Cheat binaries are on an immutable deny-list.
- **Hybrid 3-Layer Decision Engine:**
  1. **Deterministic Rules** (RAM/VRAM/thermal thresholds, hysteresis, self-shedding during heavy games/workloads).
  2. **Tiny-ML Gatekeeper** (embedded 16-feature GBDT in C++, zero Python runtime needed).
  3. **On-Demand Local AI Classifier** (optional compact GGUF model spawned inside a Kill-on-Close Job Object with strict GBNF grammar -> exits immediately to restore **0 MiB VRAM**).
- **Human-in-the-Loop Safety:**
  - 3-Tier `SafetyGuard` (`Tier 0` safe auto, `Tier 1` auto + notify, `Tier 2` explicit user approval, `Blocked`).
  - Full JSONL audit trail (`logs/audit.jsonl`) and one-click **Rollback** for reversible actions.
- **Storage Cleanup & Fast File Search (Tab 7):**
  - Parallel C++20 Win32 scanner (`FindFirstFileExW` + bounded heaps, `< 4 MB` peak RAM).
  - 3-stage exact duplicate detection (size -> partial FNV-1a -> hardware-accelerated CNG SHA-256).
  - Zero persistent disk index; fast in-RAM session search (`multi-token`, `*.ext`, `ext:`, `>100MB`, `>30d`).
  - Optional **Read-Only Admin Deep Scan / NTFS MFT Search** via `cl_elevated.exe` (strictly read-only — **zero file-deletion code**).
  - Deletion is strictly **user-initiated only** (`origin == "user"`), defaulting to **Recycle Bin** with an explicit confirmation checkbox required for **Permanent Delete**.

---

## Tested Environment

- **Hardware / OS:** Windows 11 x64 dual-GPU laptop (Intel iGPU + NVIDIA RTX dGPU, 24 GB RAM).
- **On-Demand AI Classifier:** Tested with **Spark-X 2.6 4B** (via `llama-server.exe`).
  > **Recommendation:** For classification and storage advice, use a compact **3B–8B tool-calling / JSON-instruction GGUF model** rather than a pure coding model. Pure coding models tend to be verbose or less reliable at strict schema adherence.

---

## Build & Quick Start

### Prerequisites
- Windows 10/11 x64
- Visual Studio 2022 (MSVC C++20, Desktop development with C++)
- CMake 3.24+
- Python 3 (optional, only for retraining `tools/train_gatekeeper.py` and running `test_train_script`)

### Build & Run Tests
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\build.ps1" -Config Release
ctest --test-dir "build" --output-on-failure
```

### Start Control Local
- Launch `build\cl_daemon.exe` to start the background tray icon and Mini Hardware Bar.
- Right-click the tray icon -> **Open Dashboard** (or run `build\cl_ui.exe`).

### Always Run with Windows (Auto-Start on Logon)
To have **Control Local** start silently in the background every time you sign into Windows (only `cl_daemon.exe` runs at ~5–10 MB RAM, **0 MiB dGPU VRAM**; `cl_ui.exe` only opens when you need it):

- **Option 1 — Helper script (recommended):**
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\set_autostart.ps1"
  ```
  To disable later:
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\set_autostart.ps1" -Disable
  ```
- **Option 2 — Manual PowerShell (`HKCU\...\Run`, no Admin required):**
  ```powershell
  Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" -Name "ControlLocalDaemon" -Value "`"$PWD\build\cl_daemon.exe`""
  ```
- **Option 3 — Startup folder (`shell:startup`):**
  Press `Win + R` -> type `shell:startup` -> place a shortcut pointing to `build\cl_daemon.exe`.

> **Tip:** You can also enable/disable `ControlLocalDaemon` anytime in **Tab 3 (Background & Startup)** or **Task Manager → Startup apps**.

### Optional 1-Time Admin Setup (Standby Purge & Read-Only Admin Deep Scan)
By default, Control Local runs completely in user mode. To enable **Standby Memory Purge**, optional allowlisted Windows service toggling, and **Read-Only Admin Deep Scan / NTFS MFT Search** without repeated UAC prompts:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\install_elevated_task.ps1"
```

This registers the `ControlLocalElevated` Scheduled Task once (1 UAC prompt). Future invocations run silently with zero UAC popups and execute only strictly allowlisted operations.

---

## User Guide (Hướng dẫn sử dụng)

### System Tray & Mini Hardware Bar (`Ctrl+Alt+H`)
- **System Tray Icon:** Quick access to Operating Modes (`Auto`, `Gaming`, `AI / Coding`, `Eco`, `Manual Pause`), Open Dashboard, Toggle Mini Bar, and Exit.
- **Mini Hardware Bar (`Ctrl+Alt+H`):** Press **`Ctrl+Alt+H`** from anywhere to toggle the compact always-on-top telemetry strip (CPU, RAM, dGPU temp/util/VRAM, active mode). Auto-hides during fullscreen apps when `hud_auto_hide_fullscreen` is enabled.

### Dashboard Walkthrough — 7 Tabs

#### 1. Monitor
Real-time overview of CPU, RAM (used/free/commit/cache/delta), Intel iGPU, NVIDIA RTX dGPU (temp, power, clocks, VRAM, utilization), battery state, foreground app detection, active power plan, and quick mode switching.

#### 2. Processes
Sortable live process table with RAM, private bytes, VRAM, CPU %, EcoQoS status, GPU routing preference, category, and background policy. Supports **Pin / Unpin** (`user_pinned` protects an app from automated changes), EcoQoS toggle, working-set trim, and confirmed termination of non-protected processes.

#### 3. Background & Startup
Manage background app policies (`keep_alive`, `eco_trim`, `pause_on_heavy`), pause/restore background app groups before heavy sessions, inspect and toggle `HKCU` Startup entries, and view/control optional allowlisted Windows services (when enabled).

#### 4. Hardware & Local AI / Extensions
- Manage per-app **DirectX GPU Preferences** (`HKCU` iGPU / dGPU / default) and scan folders for executables.
- Switch **Windows Power Plans** (`High Performance`, `Balanced`, `Power Saver`) and toggle transparency effects.
- Launch, stop, and configure **Local AI GGUF model profiles**, the **on-demand classifier**, and custom **`.bat` / `.cmd` / `.ps1` / `.exe` extensions**.

#### 5. Rules & Tiny-ML
Edit runtime thresholds (`ram_warn_gb`, `ram_critical_gb`, `self_shed_*`, `thermal_warn_c`, `ai_auto_idle_mins`, `poll_interval_*`, etc.), inspect the embedded 16-feature Tiny-ML Gatekeeper (version, trees, inference latency, telemetry row count, gold labels), and trigger offline retraining (`tools/train_gatekeeper.py`).

#### 6. AI Approvals & Audit / Rollback
- Review **Tier 2 Pending Proposals** (from rules or the on-demand Local AI classifier) with reasoning, app category, confidence score, and countdown timer. Approve or Reject with one click.
- Browse the complete **Audit Log** (`logs/audit.jsonl`) and click **Rollback** on reversible actions to undo changes cleanly.

#### 7. Storage Cleanup & Fast File Search (`Dọn rác & Tìm File`)
- **Fast Search Bar:** Supports:
  - Multi-token AND matching (case-insensitive): `log error 2026`
  - Wildcards: `*.gguf`, `cache_*.tmp`
  - Inline filters: `ext:log,tmp`, `>100MB`, `<50MB`, `>30d`
  - Optional checkbox **`Quét sâu Admin (MFT - chỉ đọc)`** when the elevated task is installed for near-instant whole-drive NTFS MFT filename search.
- **Cleanup Modes:**
  - **Quét rác nhanh (Quick Junk):** Temp and dev cache folders.
  - **File lớn (>200 MB):** Largest files across the selected target.
  - **Tìm trùng lặp (SHA-256):** Exact duplicate groups verified by 3-stage CNG SHA-256.
  - **Quét thư mục (Custom Folder):** Scan any folder you choose.
  - **Quét sâu Admin (chỉ đọc):** Elevated parallel metadata scan (read-only).
  - **Hủy (Cancel):** Immediately stops the scan and frees temporary RAM.
- **Manual AI Advisor (`Phân tích mục lạ bằng AI`):** Only runs when you click the button. Sends a compact summary of up to 20 ambiguous items to your configured 3B–8B tool-calling GGUF model, shows short `safe` / `review` / `keep` advice, and immediately releases 100% VRAM.
- **Safe Deletion Modal:**
  - Automated systems (`rule`, `tiny_ml`, `spark_ai`) can **never** delete files.
  - Default action: **Chuyển vào Thùng rác (Recycle Bin — An toàn)**.
  - Opt-in **Permanent Delete**: Requires checking the explicit confirmation box **`Xóa vĩnh viễn (không qua Thùng rác — không thể khôi phục)`** before the permanent delete button is unlocked.

---

## Attaching Custom GGUF Models & Scripts

Control Local keeps personal paths out of Git. Configure your own models and scripts in either of two ways:

1. **Via Dashboard Tab 4 (Hardware & Local AI / Extensions):** Edit the `llama-server.exe` path, classifier model, GGUF profiles, or `.bat` / `.ps1` script extensions and click **Save** (automatically written to `config/ai_profiles.local.json`).
2. **Directly via `config/ai_profiles.local.json`** (gitignored — copy from `config/ai_profiles.json` as a template):

```json
{
  "llama_server_exe": "C:\\path\\to\\llama-server.exe",
  "classifier": {
    "enabled": true,
    "model_path": "C:\\path\\to\\your-3b-8b-tool-calling.gguf",
    "port": 8089,
    "extra_args": "-ngl 99 -c 8192 -ctk q8_0 -ctv q8_0 -fa on --temp 0.1 -n 512"
  },
  "profiles": [
    {
      "id": "my_local_llm",
      "name": "My Local Model (Port 8080)",
      "kind": "gguf",
      "enabled": true,
      "model_path": "C:\\path\\to\\model.gguf",
      "args": "--host 127.0.0.1 --port 8080 -ngl 99 -c 16384 -fa on --jinja",
      "stop_processes": ["llama-server.exe"],
      "cleanup_dirs": [],
      "companions": []
    }
  ],
  "extensions": [
    {
      "id": "my_script",
      "name": "Custom Launcher (.bat / .ps1)",
      "kind": "script",
      "enabled": true,
      "script_path": "C:\\path\\to\\launcher.bat",
      "args": "",
      "working_dir": "C:\\path\\to",
      "show_console": true,
      "stop_processes": ["llama-server.exe"]
    }
  ]
}
```

> **Model tip:** Pick a compact **3B–8B tool-calling / JSON-instruction** GGUF model (tested with **Spark-X 2.6 4B**) for the classifier and storage advisor. It loads quickly, uses minimal VRAM, and follows strict GBNF JSON grammars reliably.

---

## Safety & Anti-Cheat Guarantees

- No memory injection, no process handle elevation, no kernel drivers.
- Immutable deny-list protects Windows core binaries, Anti-Cheat engines (`vgc.exe`, `EasyAntiCheat*.exe`, `BEService.exe`, `SGuard64.exe`, `ACE-Guard*`, etc.), foreground apps, and `user_pinned` apps.
- Storage deletion blocks drive roots, UNC/device paths, `..` traversal, symlinks/junctions, `C:\Windows` (except `Temp`), `Program Files`, `.ssh`, `.gnupg`, `.aws`, `.git`, Control Local's own folder, and active executables.
- `cl_elevated.exe` is strictly allowlisted and **READ-ONLY** for storage operations.

---

## License

Licensed under the **Apache License, Version 2.0**. See [LICENSE](LICENSE) for full terms.
