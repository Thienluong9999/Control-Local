# Control Local

**Control Local** is a lightweight, Anti-Cheat-safe native C++20 hardware, process, Local AI, and storage management suite for Windows 11. It runs as a quiet background daemon with a minimal tray icon, an optional Mini Hardware Bar (`Ctrl+Alt+H`), and a GPU-accelerated ImGui dashboard (rendered on the iGPU to keep the dGPU free).

- **License:** [Apache License 2.0](LICENSE)
- **Architecture Reference:** [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- **Developer & Extension Guide:** [docs/DEVELOPER_GUIDE.md](docs/DEVELOPER_GUIDE.md)

---

## Key Features

- **Single-EXE Multi-Call Design & Ultra-Low Footprint (v1.5.3):**
  - Ships as **one standalone native binary: `ControlLocal.exe`** (static `/MT` CRT, zero VC++ Redistributables required), dispatching into isolated runtime roles via CLI flags (`--daemon`, `--ui`, `--elevated`, `--install-task`, `--uninstall`) while delay-loading DX11/UI DLLs:
  - **Background Daemon (`ControlLocal.exe` / `--daemon`):** idles around **~8–14 MB RAM**, **`< 0.5%` CPU idle** (ETW stopped at desktop -> `~0.03%` CPU), and **0 MiB dGPU VRAM** (headless, DX11 never loaded, zero periodic `EmptyWorkingSet` page-fault thrashing, zero periodic `schtasks.exe` spawning). Double-clicking `ControlLocal.exe` while the daemon is already running automatically opens/focuses the Dashboard.
  - **Dashboard UI (`ControlLocal.exe --ui`):** instant launch with a pre-rendered live Frame 1 (no white flash or `[OFFLINE]` blink), smooth **60 FPS VSync Flip-Model DX11** (`DXGI_SWAP_EFFECT_FLIP_DISCARD`) rendered on the **Intel/AMD integrated GPU** with event-driven idle (`MsgWaitForMultipleObjects`, **`< 0.5%` CPU** when still), and exits cleanly when closed (**0 MB retained RAM**).
  - **Elevated Helper (`ControlLocal.exe --elevated --from-task`):** runs only on demand via a 1-time Scheduled Task and exits immediately (**0 MB retained RAM**).
  - **Zero-Command First-Run Setup & Permissions Dialog:** on first launch, `ControlLocal.exe` opens a compact permissions window where you can tick **Auto-start & run in background with Windows** (~8 MB RAM, 0 MiB VRAM, no Admin needed) and optionally enable the **1-time Admin Helper** (Read-Only MFT Deep Scan, Standby Purge, and ETW FPS permission, 1 UAC prompt) — without pasting any PowerShell commands. You can re-open or toggle permissions anytime from the System Tray **`Quyền & Hệ thống`** submenu or Dashboard **`Cài đặt`**.
- **Điểm mới v1.5.3 (Chuẩn bị RAM thích ứng theo cỡ Model, CLI `--prep-ai` & Chế độ Quản trị AI mở ngoài):**
  - **Dọn RAM thích ứng 3 mức (`memory/prepare_for_ai`) cho mọi cỡ model & máy (8–128 GB RAM):** Không hardcode ngưỡng GB cố định. Control Local tự tính mục tiêu RAM trống theo 3 nguồn ưu tiên: (1) `required_ram_gb` do caller truyền vào, (2) tổng dung lượng file `.gguf` (tự cộng đủ shard chia mảnh `*-00001-of-0000N.gguf`) trừ phần VRAM trống có thể offload + 15% KV + 1.5 GB đệm OS, hoặc (3) mặc định theo tỷ lệ RAM máy (kẹp trần `<= 80%` tổng RAM). Chỉ hành động đúng mức cần thiết: **Mức 0 (`skip`)** nếu RAM trống đã đủ (`>= target + 1 GB`, 0 page-fault); **Mức 1 (`trim`)** dọn tiến trình nền an toàn (luôn bỏ qua foreground, game, anti-cheat, tiến trình hệ thống, AI đang chạy và app `user_pinned` trừ khi bật `trim_pinned`); **Mức 2 (`deep`)** xả thêm Standby Cache nếu vẫn thiếu và đã cài Elevated Helper (không bao giờ đóng app người dùng).
  - **CLI 1 dòng cho mọi launcher ngoài (`ControlLocal.exe --prep-ai`):** Bất kỳ script `.bat`/`.ps1`, Ollama wrapper, LM Studio, KoboldCpp hay Neovim nào đều có thể gọi `ControlLocal.exe --prep-ai --model-path <file.gguf> --mode ai_coding --power high_perf` (hoặc `--need-ram-gb N`, `--no-standby`) để nhận 1 dòng JSON kết quả mà không cần tự code Named Pipe framing; không đổi `high_perf` khi chạy pin và thoát nhanh sau 1.5s nếu daemon chưa chạy.
  - **Tự chuẩn bị RAM trước khi bật model `.gguf` ở Tab 3:** Tùy chọn `ai_auto_prep_before_start` (mặc định bật, chỉnh tại `Cài đặt -> Local AI & Pin`) và nút **`Chuẩn bị RAM`** 1 click ngay trên Tab 3.
  - **Chế độ Quản trị Tài nguyên AI gọn gàng & Mở rộng bảo vệ runtime:** Khi máy chỉ dùng launcher ngoài hoặc Classifier (`profiles: []`, `extensions: []`), Tab 3 tự ẩn bảng `AiProfilesTbl` rỗng để mở rộng bảng GPU Routing và hiển thị khung giám sát tài nguyên AI gọn. Mở rộng danh sách bảo vệ & đo WDDM VRAM built-in cho `llama-server.exe`, `llama-cli.exe`, `litellm.exe`, `ollama.exe`, `ollama_llama_server.exe`, `llmster.exe` (LM Studio), `koboldcpp*.exe`, `tabbyapi.exe`.
  - **Hot-reload cấu hình mỗi 5 giây:** Daemon tự động nạp lại `config/ai_profiles.local.json` và `config/rules.local.json` khi file thay đổi trên đĩa (chỉ áp dụng nếu JSON hợp lệ), chấm dứt lỗi stale cache khi chỉnh file từ bên ngoài.
- **Điểm trước đó v1.5.2 (Tối ưu UX Local AI tùy chọn & tích hợp nhanh):**
  - **Gọn sạch cho máy không có Local AI:** `config/ai_profiles.json` mặc định để trống (`profiles: []`, `extensions: []`, `classifier.enabled: false`). Khi chưa cấu hình AI và không có tiến trình AI chạy ngoài, ứng dụng tự ẩn nút `Stop AI` ở Header và `Tắt nhanh Local AI` ở Tray, rút gọn card `Nguồn điện` ở Tổng quan, mở rộng bảng Phân luồng GPU ở Tab 3 (chỉ giữ 1 khung mời tùy chọn gọn nhẹ), khóa nút phân tích AI ở Tab 4 kèm tooltip, và thu gọn mục `Local AI & Pin` / đánh thức Classifier trong Cài đặt. Mọi thành phần tự xuất hiện lại ngay khi thêm profile hoặc phát hiện AI chạy ngoài.
  - **Quản lý đầy đủ trên UI (Thêm / Sửa / Nhân bản / Xóa có xác nhận):** Hỗ trợ sửa trực tiếp mọi model/script trong bảng (không cần xóa rồi thêm lại hay sửa tay JSON), nhân bản 1 click để thử nghiệm tham số khác, modal xác nhận trước khi xóa, badge cổng `:port` tự đọc từ `args`, cảnh báo `[Thiếu file]` kèm khóa nút `Chạy` khi đường dẫn hỏng, và chỉ hiện thanh thử `Phân loại AI` khi Classifier đã bật đủ cấu hình.
  - **Hộp thoại cờ lệnh dài & Tùy chọn nâng cao:** Nâng buffer `args` từ `512` byte lên `2048` byte nhiều dòng (`InputTextMultiline`, Classifier `1024` byte) để không cắt cụt lệnh MoE dài. Tích hợp 4 preset nhanh (`Tool-Calling 16K`, `Chat/Coding 32K`, `Low-VRAM MoE`, `Ollama Serve`), nút chèn nhanh cờ phổ biến, cùng mục `Tùy chọn nâng cao` chỉnh `working_dir`, `stop_processes`, `cleanup_dirs` và `companions` (RAG/embedding/reranker).
  - **Quét AI theo yêu cầu & Nhập/Xuất JSON:** Nút `Quét AI trên máy` (chỉ chạy khi người dùng bấm) kiểm tra `PATH`, Ollama mặc định và thư mục tự chọn (độ sâu `<= 2`, bỏ qua symlink/reparse point, tự gộp shard GGUF chia mảnh `*-00001-of-0000N.gguf`). Hỗ trợ nhập/xuất file `.json` (toàn bộ cấu hình hoặc từng profile lẻ, tự chống trùng `id`).
- **Điểm trước đó v1.5.1 (Hardening, WDDM VRAM & Cô lập Local AI):**
  - **Tự động xả (SELF_SHED) theo tranh chấp GPU thực tế (NVML + WDDM PDH fallback):** Daemon tách riêng `ai_vram_mb` và `non_ai_vram_mb` theo từng PID qua NVML, và tự động fallback sang PDH `\GPU Process Memory(*)\Dedicated Usage` (lọc theo LUID DXGI của card NVIDIA) khi NVML trả `NVML_VALUE_NOT_AVAILABLE` (`~0ULL`) hoặc VRAM >= `200 MB` nhưng bản đồ PID rỗng (không dùng driver Ring-0, an toàn với Anti-Cheat). Điều kiện `gpu_sustained` chỉ kích hoạt khi có ứng dụng/game không phải AI thực sự tranh chấp GPU (`non_ai_gpu_contending`), không kích hoạt nhầm khi Local AI tự dùng GPU để suy luận.
  - **Bảo vệ chống tràn RAM (OOM) 2 giai đoạn cho Local AI:** Cấu hình `ai_emergency_ram_free_gb` (mặc định `0.8 GB`, giới hạn `[0.4, 2.0] GB`) và `ai_emergency_ram_sustain_sec` (mặc định `5s`, giới hạn `[2, 30] s`) giúp dọn/trim ứng dụng nền không phải AI và gửi cảnh báo qua khay hệ thống trước, thay vì tắt AI ngay khi RAM trống còn `2.5-3.0 GB`.
  - **Miễn nhiễm SELF_SHED trong chế độ `AI Work`:** Khi ở chế độ `AI Work` (`OperatingMode::AiCoding`), hệ thống chặn việc tự động dừng AI vì áp lực RAM/GPU/game và reset bộ đếm hysteresis tương ứng, trong khi vẫn trim ứng dụng nền và cảnh báo qua khay hệ thống. Tùy chọn `thermal_auto_stop_ai` vẫn do người dùng kiểm soát riêng và chỉ áp dụng cho AI được quản lý.
  - **Bảo vệ RAM và QoS cho Local AI đang hoạt động:** `SafetyGuard::is_protected_process(..., for_kill=false)`, `MemoryController::trim_background_apps` và vòng `eco_trim` bảo vệ `llama-server.exe`, `litellm.exe`, `ollama.exe`, `ollama_llama_server.exe`, tiến trình profile được quản lý và bộ phân loại nội bộ (`is_internal_classifier_pid`) khỏi `EmptyWorkingSet()` và EcoQoS để trọng số mô hình (MoE/LLM) giữ nguyên trong RAM.
  - **Siết chặt vòng đời Local AI & `AiBridge`:** Tuần tự hóa `g_lifecycle_mtx -> g_ai_mtx`, theo dõi cặp `{pid, creation_time}` chống PID-reuse, kiểm tra chặt `AssignProcessToJobObject`/`ResumeThread`, dùng đường dẫn `System32` tường minh cho `cmd.exe`/`powershell.exe`, lọc deny-list/self/anti-cheat trên `stop_processes` và `force_all`, và kiểm tra symlink/junction (`FILE_ATTRIBUTE_REPARSE_POINT`) kèm `SafetyGuard::is_path_safe_to_delete` trước khi dọn `cleanup_dirs`. Khi bấm **`Dừng cả AI mở ngoài`** (`force_all: true`), UI hiện hộp thoại xác nhận `Xác nhận dừng tất cả AI`. `AiBridge` kiểm tra trước cổng `127.0.0.1:<port>`, VRAM trống (`>= 1500 MB`) và tranh chấp AI, phân tích JSON `/health` nghiêm ngặt (`status == "ok"`), và thoát ngay nếu tiến trình chết.
  - **Pipeline Tiny-ML sạch & độ tin cậy Daemon:** Loại trừ tiến trình Local AI khỏi `bg_heavy_ram_gb` và `unknown_heavy_count`. Đặc trưng `f6` truyền GPU utilization tranh chấp thực tế từ tiến trình không phải AI (`0.0` khi AI chạy độc lập). `tools/train_gatekeeper.py` cập nhật Oracle với **24-case Safety Regression Suite** (chặn `RULE_ACTION` sai khi RAM trống cao trên ngưỡng cảnh báo và chặn `SELF_SHED` sai khi GPU tải cao không fullscreen lúc `ai_running=0`). Daemon dùng `std::atomic<bool>` cho `self_shed_active`, xuất bản snapshot tươi trước trim/EcoQoS/thermal/shed, cổng trễ `3s` cho `ml_shed`, merge JSON từng phần trên `update_rules` với kẹp `poll_interval >= 250 ms`, ghi `audit.jsonl` tuần tự (`audit_io_mtx_`), và cân chỉnh RAM đơn điệu (`self_shed_ram_free_gb < ram_total - ram_critical_gb` với máy `>= 12 GB`).
  - **Tách bạch cấu hình chung và cấu hình theo máy:** `config/rules.json` giữ giá trị tổng quát (`ram_is_flex_dual: false`, `ram_dual_channel_limit_gb: 0.0`, `ai_emergency_ram_free_gb: 0.8`, `ai_emergency_ram_sustain_sec: 5`). Các thông số đặc thù phần cứng từng máy (như ngưỡng Flex Dual RAM) phải đặt trong `config/rules.local.json` (đã gitignore).
- **v1.4.1 Gaming OSD & Real-Time FPS (Anti-Cheat Safe, 0 MiB dGPU VRAM):**
  - **Real-time FPS metrics via Windows ETW:** live **FPS**, **Frametime (ms)**, **Average FPS**, **1% Low FPS**, **0.1% Low FPS** (optional toggle), and a **Frametime / FPS graph** collected via kernel Event-ID-filtered Windows ETW (`DXGI`, `D3D9`, `DxgKrnl`) with zero DLL injection, zero DirectX/Vulkan hooks, zero memory reads, and **0 MiB dGPU VRAM**.
  - **Auto-Morph between Desktop and Game/3D:** shows the classic Mini Hardware Bar on the desktop with ETW stopped (`~0.03%` CPU), automatically hides the Mini Bar and shows the translucent click-through Gaming OSD after entering a game/3D app (`1.5s` hysteresis; desktop, launchers, browsers, IDEs, and media players are excluded even in fullscreen or `Gaming` mode). Closing a game process restores the classic Mini Bar (`HWND_TOPMOST`) in **`< 1s`**, while Alt-Tabbing while the game remains running uses the configurable delay (`1–8s`, default **`3s`**).
  - **MSI Afterburner-style customizable OSD:** defaults to the 5 core FPS metrics (plus API/app tag) and lets you toggle individual **GPU** (`%`, `°C`, VRAM, Power `W`, Clock `MHz`), **CPU** (`%`, `°C`, turbo clock), and **System** (`RAM`, `Battery/AC`, Clock `HH:MM`) metrics inside **Dashboard `Cài đặt` -> `Gaming OSD (MSI)`**. Includes **4 one-click presets**, a **30s live preview**, **4 auto-fit layouts** (`card`, `msi` vertical table, `strip`, `minimal`), **4 color themes** (`modern`, `msi_classic`, `neon`, `mono`), scale **`85–140%`**, refresh **`2 / 4 / 8 Hz`**, border and graph height (`24 / 34 / 48 px`) options, 4 corners or drag-unlock positioning, and **0–90% flat alpha transparency** with zero DWM blur-behind overhead.
  - **Tray quick controls & ETW permission:** System Tray **`Gaming OSD & FPS`** submenu provides quick metric toggles, 2 presets, layout switching, and **`Mở Cài đặt Gaming OSD (Kiểu MSI)...`**. ETW requires a 1-time user permission (`Performance Log Users` group via `--install-task` + ~50 ms `ControlLocalElevated` fallback for immediate same-session use). Supports **Borderless Fullscreen**, **Windowed**, and **DX12 / DX11 Flip-Model (Fullscreen Optimizations)** games; legacy **True Exclusive Fullscreen (FSE)** is intentionally not hooked to keep Anti-Cheat safety intact.
- **v1.4.0 Performance Highlights:**
  - **Instant Launch & Pre-Rendered Live Frame 1:** waits briefly for the initial live snapshot before showing the window, eliminating blank flashes and `[OFFLINE]` flickers.
  - **Smooth 60 FPS VSync Flip-Model DX11 on iGPU:** adaptive event-driven rendering sleeps with `MsgWaitForMultipleObjects` when idle (`< 0.5%` CPU) and wakes in `< 1 ms` on input or new telemetry.
  - **Persistent Keep-Alive Named Pipe IPC:** reuses a single overlapped pipe connection per Dashboard session (sub-3 ms round-trips, minimal thread/handle churn).
  - **Lazy On-Demand PDH iGPU Telemetry:** `\GPU Engine(*)` is only collected while the Dashboard is open; when closed, the daemon skips the expensive PDH enumeration completely.
  - **Zero Periodic `EmptyWorkingSet` Thrashing:** removed the 20 s daemon working-set purge loop and post-Frame-1 UI trim so scrolling, interaction, and background operation stay jitter-free.
  - **Single-Read Registry & Zero-Spawn Task Checks:** reads `UserGpuPreferences` once per scan cycle and checks `ControlLocalElevated` presence via `GetFileAttributesW` instead of spawning `schtasks.exe`.
- **Automatic First-Run Hardware Calibration & Cross-PC Telemetry:**
  - On first launch, Control Local detects your machine's real physical RAM and dGPU VRAM and automatically calibrates safe thresholds (`ram_warn_gb = 70%`, `ram_critical_gb = 88%`, plus `self_shed_ram_free_gb`, `wake_ai_min_ram_free_gb`, and `wake_ai_min_vram_free_mb`).
  - Calibrated values and Mini Bar dock preferences are saved to gitignored **`config/rules.local.json`**, so upgrades and Git pulls never overwrite your machine's settings.
  - **100% User-Mode CPU Temperature & Real Turbo Boost Clock:** reads CPU temperature (`°C`) via Windows PDH `\Thermal Zone Information(*)` (gracefully displays `N/A` with an Anti-Cheat safety tooltip on desktop motherboards without ACPI thermal zones — zero Ring-0 drivers) and computes real-time Turbo Boost clock (`GHz`) via `\Processor Information(_Total)\% Processor Performance`, alongside auto-detected CPU/GPU names and core/thread counts.
  - **Broad PC Compatibility:** automatically discovers all fixed drives (`C:, D:, F:, ...`), detects Desktop PCs without a battery (`Nguồn điện (AC)` instead of a fake `100%`), and supports both **Intel and AMD iGPU** utilization telemetry.
  - RAM warning/critical colors and chart reference lines on both the Mini Hardware Bar and Dashboard adapt dynamically to your calibrated rules.
  - The offline Tiny-ML trainer (`tools/train_gatekeeper.py`) also auto-detects host RAM/VRAM (with optional `--ram-gb` and `--vram-mb` overrides) to scale synthetic training and regression tests proportionally.
- **NVIDIA GPU Support & Optimization (Plus Intel / AMD iGPU Compatibility):**
  - **Direct NVIDIA NVML Telemetry (`nvml.dll`) + WDDM PDH Fallback:** reads real-time GPU utilization (`%`), memory controller utilization, temperature (`°C`), VRAM used/free/total, **per-PID graphics & compute VRAM usage**, power draw (`W`), graphics/memory clocks (`MHz`), and P-state on NVIDIA GeForce/RTX/GTX GPUs (GPU index `0`), with zero Ring-0 drivers. On Windows WDDM when NVML returns `NVML_VALUE_NOT_AVAILABLE` (`~0ULL`) or VRAM >= `200 MB` with an empty process map, Control Local falls back to user-mode PDH `\GPU Process Memory(*)\Dedicated Usage` filtered by the NVIDIA DXGI adapter LUID (`VendorId == 0x10DE`).
  - **Zero dGPU VRAM Footprint:** the daemon, Mini Hardware Bar, and Gaming OSD never load `d3d11.dll` (**0 MiB NVIDIA VRAM**). On dual-GPU systems (Intel/AMD iGPU + NVIDIA dGPU), the Dashboard (`--ui`) automatically renders on the integrated GPU and sets `GpuPreference=1` to avoid waking or consuming VRAM on the NVIDIA card.
  - **GPU-Aware Calibration, Routing & Protection:** first-run calibration scales `wake_ai_min_vram_free_mb` to your card's actual VRAM, Tab 3 manages per-app Windows GPU Preferences (`iGPU` / `dGPU`), thermal protection monitors sustained NVIDIA temperatures, and `SELF_SHED` instantly stops optional Local AI processes to free VRAM for games.
  - **Single-GPU & AMD Notes:** on desktop PCs with only a discrete NVIDIA GPU (no iGPU), NVML monitoring and Gaming OSD work at full fidelity while the optional Dashboard safely falls back to software WARP DX11 so it stays off the dGPU. On iGPU-only Intel/AMD systems, NVML metrics gracefully report `N/A` while PDH iGPU utilization and ETW FPS remain active.
- **Anti-Cheat Safe by Design:** Zero `PROCESS_VM_READ`/`PROCESS_VM_WRITE`, zero `PROCESS_ALL_ACCESS`, zero Ring-0 drivers (`WinRing0`), zero global hooks (`SetWindowsHook`), and zero `CreateRemoteThread`. Protected system processes and known Anti-Cheat binaries are on an immutable deny-list.
- **Hybrid 3-Layer Decision Engine:**
  1. **Deterministic Rules** (calibrated RAM/VRAM/thermal thresholds, hysteresis, self-shedding during heavy games/workloads).
  2. **Tiny-ML Gatekeeper** (embedded 16-feature GBDT in C++, zero Python runtime needed).
  3. **On-Demand Local AI Classifier** (optional compact GGUF model spawned inside a Kill-on-Close Job Object with strict GBNF grammar -> exits immediately to restore **0 MiB VRAM**).
- **Human-in-the-Loop Safety:**
  - 3-Tier `SafetyGuard` (`Tier 0` safe auto, `Tier 1` auto + notify, `Tier 2` explicit user approval, `Blocked`).
  - A compact top **Approval Banner** appears on any tab whenever a Tier-2 AI proposal awaits approval.
  - Full JSONL audit trail (`logs/audit.jsonl`) and one-click **Rollback** for reversible actions.
- **Storage Cleanup & Fast File Search (Tab 4 — v1.3.0 Hardened):**
  - Parallel C++20 Win32 scanner (`FindFirstFileExW` + bounded heaps, `< 4 MB` peak RAM).
  - **Verified Junk Allowlist:** Only 100% regeneratable caches and `Temp > 24h` (skipping locked/in-use files, multi-profile browser `Cache\Cache_Data` / `Code Cache` without touching passwords/bookmarks/history, Firefox `cache2\entries`, CrashDumps/WER, Discord/VS Code cache, and pip/npm/NuGet/Yarn cache) are marked **`An toàn`**. `%USERPROFILE%\.cache`, `pnpm\store`, and `Windows Update` (`SoftwareDistribution\Download`) are explicitly excluded to prevent breaking AI models, dev workspaces, or Windows.
  - **AI Anti-Hallucination Safety Lock:** The manual Local AI advisor can only explain items or downgrade to `Nên giữ` (`keep`), and can **never** auto-promote a file to `An toàn` (`safe`).
  - **Strict Scope Isolation & Smart Duplicate Keeper:** `File lớn` and `Trùng lặp SHA-256` (3-stage: size -> partial FNV-1a -> hardware-accelerated CNG SHA-256) skip OS/App/Game install directories and binary/VM extensions (`.dll`, `.exe`, `.pak`, `.vhdx`, etc.), with deterministic original-file **`[Giữ]`** ranking.
  - Zero persistent disk index; fast in-RAM session search (`multi-token`, `*.ext`, `ext:`, `>100MB`, `>30d`).
  - Optional **Read-Only Admin Deep Scan / NTFS MFT Search** via `ControlLocal.exe --elevated` (strictly read-only — **zero file-deletion code**).
  - Deletion is strictly **user-initiated only** (`origin == "user"`), defaulting to **Recycle Bin** with an explicit confirmation checkbox required for **Permanent Delete**.

---

## Supported GPUs & Tested Environment

- **Dedicated GPUs:** Full telemetry, per-PID VRAM, thermal guard, and Gaming OSD GPU metrics supported for **NVIDIA GPUs** via NVML (`nvml.dll`, GPU index `0`).
- **Integrated GPUs:** Intel (`0x8086`) and AMD Radeon iGPU utilization telemetry via DXGI/PDH; dual-GPU Dashboard rendering pins to the iGPU automatically.
- **Tested Environment:** Windows 11 x64 dual-GPU laptop (Intel iGPU + NVIDIA RTX dGPU, 24 GB RAM).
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

### Standalone Portable Release Package (No VC++ Redistributable Required)
Builds are compiled with the static MSVC runtime (`/MT`), so the binaries run standalone on clean Windows 10/11 machines without installing Visual C++ Redistributables. To create a portable Release `.zip`:
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\package_release.ps1"
```
This packages the binaries, public templates, and scripts while excluding local overrides (`config/rules.local.json`, `config/ai_profiles.local.json`), logs, and runtime state.

### Start Control Local & Zero-Command First-Run Setup
- Launch `build\ControlLocal.exe` (or double-click `ControlLocal.exe` in a portable folder). On **first launch**, a compact **First-Run Setup & Permissions Dialog** opens automatically so you can tick:
  - **Auto-start & run in background with Windows** (~8 MB RAM, 0 MiB VRAM, no Admin required).
  - **Optional 1-time Admin Helper** (enables Read-Only MFT Deep Scan & Standby Purge with a single UAC prompt).
- No PowerShell commands are required. You can re-open or toggle these permissions anytime from the System Tray **`Quyền & Hệ thống`** submenu or Dashboard **`Cài đặt`**.
- Double-click `ControlLocal.exe` again anytime, click **UI** on the Mini Bar, or right-click the tray icon -> **Mở Full UI** (or run `build\ControlLocal.exe --ui`).

### Always Run with Windows (Auto-Start on Logon)
The easiest way is **1-click UI**: tick **Auto-start** in the First-Run Permissions Dialog, toggle it from the System Tray **`Quyền & Hệ thống`** submenu, or use **Dashboard → `Cài đặt`** (or **Tab 2 `Ứng dụng` → `Khởi động`** / **Task Manager → Startup apps**). Only the daemon process (`ControlLocal.exe --daemon`) runs silently at ~8–14 MB RAM, **0 MiB dGPU VRAM**; `--ui` only opens when you need it.

- **CLI alternative — Helper script:**
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\set_autostart.ps1"
  ```
  To disable later:
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\set_autostart.ps1" -Disable
  ```
- **CLI alternative — Manual PowerShell (`HKCU\...\Run`, no Admin required):**
  ```powershell
  Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" -Name "ControlLocalDaemon" -Value "`"$PWD\build\ControlLocal.exe`" --daemon"
  ```
- **CLI alternative — Startup folder (`shell:startup`):**
  Press `Win + R` -> type `shell:startup` -> place a shortcut pointing to `build\ControlLocal.exe --daemon`.

### Optional 1-Time Admin Setup (Standby Purge & Read-Only Admin Deep Scan)
By default, Control Local runs completely in user mode. To enable **Standby Memory Purge**, optional allowlisted Windows service toggling, and **Read-Only Admin Deep Scan / NTFS MFT Search** without repeated UAC prompts, tick **1-time Admin Helper** in the First-Run Permissions Dialog, or toggle it anytime via the System Tray **`Quyền & Hệ thống`** submenu or Dashboard **`Cài đặt`** (1 UAC prompt).

- **CLI alternatives:**
  ```powershell
  build\ControlLocal.exe --install-task
  ```
  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\install_elevated_task.ps1"
  ```

This registers the `ControlLocalElevated` Scheduled Task once (1 UAC prompt). Future invocations run silently with zero UAC popups and execute only strictly allowlisted operations.

### Uninstalling Control Local (Gỡ cài đặt hoàn toàn)
Control Local provides 3 clean ways to uninstall completely:

1. **1-Click UI (recommended):** Open the System Tray menu **`Quyền & Hệ thống → Gỡ cài đặt hoàn toàn...`** or Dashboard **`Cài đặt → Gỡ cài đặt`**.
2. **Built-in CLI uninstaller:**
   ```powershell
   build\ControlLocal.exe --uninstall
   ```
   Pass `--purge-data` to also delete local config overrides, runtime data, and logs:
   ```powershell
   build\ControlLocal.exe --uninstall --purge-data
   ```
3. **PowerShell script:**
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\uninstall.ps1"
   ```
   Pass `-PurgeData` to also remove local overrides, data, and logs:
   ```powershell
   powershell -NoProfile -ExecutionPolicy Bypass -File "scripts\uninstall.ps1" -PurgeData
   ```

**What is cleanly removed:**
- Running `ControlLocal.exe` processes (`--daemon`, `--ui`).
- `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` autostart entry (`ControlLocalDaemon`).
- `ControlLocal.exe` entry in `HKCU\Software\Microsoft\DirectX\UserGpuPreferences`.
- `ControlLocalElevated` Scheduled Task (if installed).
- *(Optional, with `--purge-data` / `-PurgeData` or UI option)*: `config/*.local.json`, `data/`, and `logs/`.

---

## User Guide (Hướng dẫn sử dụng)

### Unified 5 Operating Modes (Mini Bar ↔ System Tray ↔ Dashboard Header)
All three surfaces use the exact same mode names and semantic colors so the active state is unmistakable:

| Mode | Color | Purpose |
|---|---|---|
| **`Auto`** | Green | Default smart mode: rules + Tiny-ML manage trimming, EcoQoS, and idle AI automatically |
| **`Gaming`** | Orange | Prioritizes gaming responsiveness and reduces background contention |
| **`AI Work`** | Purple | Keeps headroom ready for Local AI workloads; blocks automatic RAM/GPU/game SELF_SHED kills while still trimming non-AI background apps and warning via tray (opt-in `thermal_auto_stop_ai` still applies to managed AI only) |
| **`Eco`** | Cyan | Aggressive power-saving & background efficiency |
| **`Manual`** | Gray | Pauses all automated interventions while keeping telemetry and manual controls active |

### Gaming OSD & Real-Time FPS (v1.4.1)
Control Local switches automatically between the desktop **Mini Hardware Bar** and a translucent click-through **Gaming OSD**:

- **Desktop state:** classic Mini Hardware Bar is shown; ETW tracing is stopped (`~0.03%` CPU).
- **Game / 3D state:** detected after `1.5s` of sustained game/3D activity (or immediately in `Gaming` mode when a real 3D/game signal is active). Empty desktop, game launchers (Steam, Riot Client, Epic, Battle.net, Ubisoft, EA, GOG), browsers, IDEs, chat, and media players are excluded even in fullscreen or `Gaming` mode. When `hide_mini_bar_in_game` is enabled, the Mini Bar hides only while a game is actually detected.
- **Fast exit & Alt-Tab restoration:** closing the tracked game process disables the OSD and restores the classic Mini Hardware Bar (`HWND_TOPMOST`) to its docked edge in **`< 1s`**. Alt-Tabbing while the game remains running waits for the configured delay (`1–8s`, default **`3s`**). An optional setting (`auto_reset_gaming_mode_on_exit`) resets `Gaming` mode back to `Auto` on process exit.
- **FPS & hardware metrics:** defaults to 5 core FPS metrics (**FPS**, **Frametime (ms)**, **Average FPS**, **1% Low FPS**, **Frametime / FPS graph**) plus API/app tag, measured via Anti-Cheat-safe Windows ETW (`DXGI`, `D3D9`, `DxgKrnl`) with kernel Event ID filtering, zero DLL injection, zero DirectX/Vulkan hooks, and **0 MiB dGPU VRAM**.
- **Customizable metrics & appearance (`Cài đặt` -> `Gaming OSD (MSI)`):**
  - 4-column metric checklist: **FPS** (7 items including **`0.1% Low FPS`**), **GPU** (`%`, `°C`, VRAM, separate Power `W` & Clock `MHz`), **CPU** (`%`, `°C`, turbo clock), and **System** (`RAM`, `Pin / Nguồn AC`, `Đồng hồ HH:MM`). The OSD auto-fits strictly to the enabled rows.
  - 4 one-click presets: **`Mặc định Chỉ FPS`**, **`Gaming + Nhiệt độ CPU/GPU`**, **`MSI Đầy đủ`**, and **`Tối giản`**.
  - 4 layouts: **Thẻ kính tối (`card`)**, **Bảng dọc kiểu MSI (`msi`)**, **Thanh siêu mảnh (`strip`)**, and **Trong suốt 0% (`minimal`)**.
  - 4 color themes: **`modern`**, **`msi_classic`**, **`neon`**, and **`mono`**.
  - Appearance tuning: scale **`85–140%`**, refresh rate **`2 / 4 / 8 Hz`**, opacity **`0–90%`** (flat alpha, zero DWM blur-behind), optional border, graph mode (`frametime` / `fps`), graph height (`24 / 34 / 48 px`), and 4 screen corners or unlocked custom drag position (`custom_x`, `custom_y`).
  - **`Xem trước trực tiếp (30s)`:** previews the live OSD directly on the desktop using synthetic FPS data (including `0.1% Low`) alongside real CPU/GPU/RAM readings while you tune layout, theme, metrics, and scale.
- **Global hotkeys:**

| Hotkey | Action |
|---|---|
| `Ctrl+Alt+F` | Toggle Gaming OSD on/off (manual override; turning off at desktop clears override and restores Mini Bar immediately) |
| `Ctrl+Alt+G` | Cycle layout (`card` -> `msi` -> `strip` -> `minimal` -> `card`) |
| `Ctrl+Alt+Shift+F` | Unlock/lock mouse drag to reposition the OSD |
| `Ctrl+Alt+R` | Reset session Average FPS, 1% Low FPS, and 0.1% Low FPS |
| `Ctrl+Alt+H` | Toggle the desktop Mini Hardware Bar |

- **System Tray submenu (`Gaming OSD & FPS`):** includes **`Mở Cài đặt Gaming OSD (Kiểu MSI)...`** (jumps directly to `Cài đặt` -> `Gaming OSD (MSI)` via `--tab=osd` or `WM_APP + 11` if the Dashboard is already open), **`Chọn chỉ số nhanh`** (`GPU % & °C`, `GPU VRAM & W/MHz`, `CPU % & °C & GHz`, `RAM`, `0.1% Low`, `Biểu đồ`, plus presets `Mặc định Chỉ FPS` and `MSI Đầy đủ`), toggle OSD, toggle auto-switch, switch among all 4 layouts, pick corner/drag unlock, opacity (`0%`, `45%`, `72%`, `88%`), graph mode, `Xem trước 30s`, and Reset Avg.
- **1-time ETW permission & fullscreen scope:** running `--install-task` (or clicking **`Cấp quyền ETW 1 lần`** in Settings) adds your user to the Windows `Performance Log Users` group (`S-1-5-32-559`) and enables the allowlisted `ControlLocalElevated` fallback (`fps-etw-start` / `fps-etw-stop`, ~50 ms execution, 0 MB retained RAM) for immediate same-session tracing without rebooting. If permission has not been granted yet, the OSD still displays CPU/GPU/RAM metrics cleanly without crashing. Borderless Fullscreen, Windowed, and DX12/DX11 Flip-Model games are supported; legacy True Exclusive Fullscreen (FSE) is intentionally not hooked.

### System Tray & Mini Hardware Bar (`Ctrl+Alt+H`)
- **System Tray Icon:** Quick access to all 5 unified modes (`Auto`, `Gaming`, `AI Work`, `Eco`, `Manual`) with a checkmark on the active mode, the **`Gaming OSD & FPS`** submenu, the **`Quyền & Hệ thống`** submenu (re-open First-Run Permissions Dialog, toggle Auto-Start / 1-time Admin Helper, or **`Gỡ cài đặt hoàn toàn...`**), Open Dashboard, Toggle Mini Bar, and Exit.
- **4-Edge Auto-Rotating Mini Hardware Bar (`Ctrl+Alt+H`):** Press **`Ctrl+Alt+H`** from anywhere to toggle the compact always-on-top telemetry strip (CPU `%` + `°C`, RAM colored dynamically from your calibrated `rules.local.json`, dGPU temp/util/VRAM, and active mode pill including `SHED` overlay when self-shedding).
  - **Auto-Rotate & Snap:** drag near **Top** or **Bottom** for the horizontal bar, or drag near **Left** or **Right** to automatically rotate into a slim vertical dock.
  - **Right-Click Context Menu:** pin directly to any edge (`Trên` / `Dưới` / `Trái (Dọc)` / `Phải (Dọc)`), hide the bar, or open the Dashboard.
  - **Persistence & Display Resilience:** remembers the last dock edge and position in `config/rules.local.json`, scales crisply with **Per-Monitor DPI v2**, and automatically re-clamps on display/resolution changes (`WM_DISPLAYCHANGE` / `WM_DPICHANGED`) so it never gets lost off-screen.
  - **`Gaming` / `AI` quick buttons:** Highlight brightly in Orange / Purple when active; clicking an already-active mode button toggles cleanly back to **`Auto`**.
  - **`Trim` button:** Triggers a quick working-set trim and flashes **`OK`** briefly for instant visual feedback.
  - **`Bg` button:** Indicates whether background app groups are currently paused (`Bg:ON`).
  - **Fullscreen Auto-Hide:** hides automatically during both **Exclusive** and **Borderless Fullscreen** apps/videos when `hud_auto_hide_fullscreen` is enabled.

### Dashboard Walkthrough — 4 Main Tabs + `Cài đặt & Nhật ký`
The Dashboard Header shows 5 clean 1-click mode buttons (`Auto`, `Gaming`, `AI Work`, `Eco`, `Manual`) plus `[Trim RAM]`, `[Mini Bar]`, status badges, and `[Stop AI]` (chỉ hiện khi máy đã cấu hình Local AI hoặc phát hiện tiến trình AI đang chạy). Whenever a Tier-2 AI proposal awaits confirmation, a compact yellow **Approval Banner** appears at the top of the window across every tab with inline `[Duyệt]`, `[Từ chối]`, and `[Xem tất cả]` buttons.

#### 1. `Tổng quan` (Monitor)
4 live auto-scaled charts (CPU with `% | GHz | °C` and auto-detected CPU name/core count, RAM with dynamic calibrated warning line, iGPU, and dGPU with auto-detected GPU name + temp/VRAM/utilization), a compact **Gaming / Rendering FPS** strip (shown while a game/3D app or ETW session is active, with FPS, frametime, Avg, 1% Low, frametime plot, Reset, and OSD toggle), a compact **Power (Desktop AC / Battery) / Local AI / Fixed Disks** strip, and the **Top 5 RAM** applications list.

#### 2. `Ứng dụng` (Apps & Startup)
Unified into 2 sub-tabs (no duplicate process tables):
- **`Đang chạy`:** Live sortable process table with quick filters (`Chỉ User apps`, `Chỉ App nền`, `Dùng VRAM`, `Đã ghim`), inline background policy selector (`Giữ | Eco+Trim | Tạm đóng`), toolbar `[Tạm đóng nhóm nền]` / `[Khôi phục nhóm]`, and per-app `Trim` / `Eco` / `iGPU` / `dGPU` / `Ghim` / `Đóng` actions.
- **`Khởi động`:** Inspect and toggle `HKCU` Startup entries (including `ControlLocalDaemon`).

#### 3. `GPU & Local AI`
- Manage per-app **DirectX GPU Preferences** (`HKCU` `iGPU` / `dGPU` / `User Pin`) and scan game/app folders for executables.
- Configure and launch **dynamic GGUF Local AI profiles**, the **on-demand classifier**, and custom **`.bat` / `.cmd` / `.ps1` / `.exe` extensions**.
- Phân biệt rõ trạng thái tiến trình AI: **`Đang chạy (ControlLocal quản lý): <model>`** và **`Đang chạy bên ngoài (không tự dừng)`**, đồng thời tách bạch VRAM (`ai_vram_mb` / `non_ai_vram_mb` / `rtx_vram_used_mb`) khi AI chạy hoặc hiển thị **`ĐÃ TẮT`** (kèm VRAM ứng dụng khác nếu >= `100 MB`). Nút **`Dừng AI`** mặc định (cả trên thanh tiêu đề và Tab 3) chỉ dừng tiến trình do Control Local quản lý (`{}`). Khi phát hiện AI mở ngoài, nút phụ **`Dừng cả AI mở ngoài`** mới xuất hiện và yêu cầu hộp thoại xác nhận **`Xác nhận dừng tất cả AI`** trước khi gửi `{"force_all": true}`.
- Compact **Windows Power Plan** selector and **Elevated Helper** status strip.

#### 4. `Dọn rác & File` (Storage Cleanup & Fast File Search)
- **Fast Search Bar:** Supports multi-token AND matching (`log error 2026`), wildcards (`*.gguf`, `cache_*.tmp`), inline filters (`ext:log,tmp`, `>100MB`, `<50MB`, `>30d`), and optional **`Quét sâu Admin (MFT - chỉ đọc)`** when the elevated task is installed.
- **Cleanup Modes:** **Quét rác nhanh (Quick Junk)** (uses the **Verified Junk Allowlist** — only 100% regeneratable caches & `Temp > 24h`, skipping in-use files; excludes `%USERPROFILE%\.cache`, `pnpm\store`, and `Windows Update`), **File lớn (>200 MB)**, **Tìm trùng lặp (SHA-256)** via 3-stage CNG SHA-256 (both enforce **Strict Scope Isolation** skipping OS/App/Game install directories and binary/VM extensions `.dll`, `.exe`, `.pak`, `.vhdx`, with deterministic `[Giữ]` ranking), **Quét thư mục (Custom Folder)**, **Quét sâu Admin (chỉ đọc)**, and **Hủy (Cancel)**.
- **Manual AI Advisor (`Phân tích mục lạ bằng AI`):** Runs only on click, inspects up to 20 ambiguous items using your configured 3B–8B tool-calling GGUF model, and releases 100% VRAM immediately. Protected by an **Anti-Hallucination Safety Lock**: AI can explain or downgrade to **`Nên giữ`** (`keep`), never auto-promote an item to **`An toàn`** (`safe`).
- **Safe Deletion Modal:** Automated systems (`rule`, `tiny_ml`, `spark_ai`) can **never** delete files. Defaults to **Chuyển vào Thùng rác (Recycle Bin — An toàn)**; **Permanent Delete** requires checking an explicit confirmation checkbox first. Displays a warning when selected items include `Xem xét` or `Nên giữ` risk levels.

#### `Cài đặt & Nhật ký [N]` (Modular Settings Hub, Tiny-ML, Approvals & Audit)
Keeps the exact **2 top-level tabs** (`Cài đặt` and `Duyệt AI & Nhật ký [N]`) with no extra sub-tabs. Inside **`Cài đặt`**, controls are organized as a **2-column Modular Settings Hub**: the left list selects a module and the right pane renders only the active module.

- **`Cài đặt` (6 modules):**
  1. **`Hệ thống & Ngưỡng`** (`general`): `Tự cân chỉnh` / `Lưu cài đặt` / `Tải lại` action bar, RAM warn/critical thresholds, thermal warn and auto-stop AI (chỉ áp dụng cho AI do Control Local quản lý), AI idle/battery rules, `ai_emergency_ram_free_gb` (`0.4-2.0 GB`, mặc định `0.8 GB`) và `ai_emergency_ram_sustain_sec` (`2-30 s`, mặc định `5 s`), kèm chỉ báo `[Chưa lưu]` khi thay đổi.
  2. **`Gaming OSD (MSI)`** (`osd`): enable toggle, `Xem trước trực tiếp (30s)`, drag unlock, Reset Avg, 1-click ETW permission button (when needed), 4 presets, 4-column metric checklist (FPS incl. `0.1% Low`, GPU, CPU, System), 4 layouts (`card`, `msi`, `strip`, `minimal`), 4 themes (`modern`, `msi_classic`, `neon`, `mono`), corner/scale (`85–140%`)/opacity (`0–90%`)/border/graph height (`24/34/48 px`)/refresh (`2/4/8 Hz`), and auto-morph settings (`exit_delay_sec` `1–8s`, `auto_reset_gaming_mode_on_exit`). Every change saves and applies live.
  3. **`Mini Hardware Bar`** (`mini_bar`): show/hide toggle (`Ctrl+Alt+H`), 4-edge quick dock buttons (`Trên`, `Dưới`, `Trái (Dọc)`, `Phải (Dọc)` via `set_hud_dock`), fullscreen auto-hide, Flex RAM Dual/Single-Ch toggle and threshold, and global hotkey reference table.
  4. **`Tự động hóa & Tiny-ML`** (`automation`): Tiny-ML status, `Huấn luyện lại theo thói quen`, and learned `Hồ sơ ứng dụng đã học` table (Pin/Unpin).
  5. **`Quyền & Gỡ cài đặt`** (`permissions`): Auto-Start toggle, 1-time Admin Helper status/button, button to re-open the permissions dialog, and `Gỡ cài đặt...` modal (optional `purge_data`).
  6. **`Nâng cao`** (`advanced`): `SELF_SHED` thresholds, `thermal_sustain_sec`, `bg_trim_min_mb`, `wake_ai` limits, `proposal_timeout_sec`, polling intervals, and Tiny-ML memory/latency details.
- **`Duyệt AI & Nhật ký`:** Full queue of **Tier-2 Pending Proposals** (reasoning, category, confidence, countdown, `[Duyệt]` / `[Từ chối]`) and the complete **Audit Log** (`logs/audit.jsonl`) with one-click **Rollback** for reversible actions.

---

## Attaching Custom GGUF Models & Scripts

Control Local keeps personal paths out of Git. Local AI hoàn toàn **tùy chọn** — ứng dụng tự động chuyển đổi giữa **Chế độ gọn (chưa có AI)** và **Chế độ đầy đủ (có AI)** dựa trên `is_local_ai_configured` (có ít nhất 1 trong: `llama_server_exe`, `classifier.model_path`, `profiles`, `extensions`, hoặc đang có tiến trình AI chạy ngoài) và `is_ai_classifier_ready` (cả 3 đều đúng: `classifier.enabled == true`, có `llama_server_exe`, và có `classifier.model_path`).

### Không có gì vs Có Local AI (so sánh hành vi)

| Khu vực | Khi KHÔNG có Local AI (mặc định, chưa cấu hình & không có AI chạy ngoài) | Khi CÓ Local AI (đã thêm engine/model/script hoặc phát hiện AI chạy ngoài) |
|---|---|---|
| **Header Dashboard** | Ẩn nút `Stop AI` cho gọn thanh trên. | Hiện nút `Stop AI` (chỉ dừng AI do Control Local quản lý; bị khóa nếu chỉ có AI mở ngoài). |
| **System Tray** | Ẩn mục `Tắt nhanh Local AI`. | Hiện mục `Tắt nhanh Local AI`. |
| **Tab 1 (`Tổng quan`)** | Card tiêu đề `Nguồn điện`, không hiện dòng trạng thái AI. | Card `Nguồn & Local AI`: hiện trạng thái chạy/rảnh, hoặc `Local AI: Đã tắt` (kèm VRAM ứng dụng khác nếu `>= 100 MB`). |
| **Tab 3 (`GPU & Local AI`)** | Bảng Phân luồng GPU tự mở rộng rộng hơn; khung Local AI thu gọn thành dải tùy chọn với 3 nút: `+ Thêm Model / Script`, `Quét AI trên máy`, `Nhập JSON`. Không hiện thanh thử `Phân loại AI`. | Hiện đầy đủ thanh công cụ 2 hàng (`+ Thêm Model`, `+ Thêm Script`, `Quét AI`, `Cài đặt AI`, `Nhập JSON`, `Xuất JSON`, `Dừng AI`, và nút `Dừng cả AI mở ngoài` có xác nhận khi phát hiện phiên ngoài), bảng `AiProfilesTbl` kèm badge `:port` / `[Thiếu file]` và nút `Chạy` / `Sửa` / `Nhân bản` / `Xuất` / `Xóa`. Thanh thử `Phân loại AI` chỉ hiện khi Classifier đã bật đủ 3 điều kiện. |
| **Tab 4 (`Dọn rác & File`)** | Nút `Phân tích mục lạ bằng AI` bị khóa kèm tooltip hướng dẫn cấu hình tùy chọn tại Tab 3. | Vẫn khóa nếu chưa bật đủ Classifier; mở khóa ngay khi `classifier.enabled == true` kèm đủ `llama_server_exe` và `classifier.model_path`. |
| **Cài đặt (`Hệ thống & Ngưỡng` & `Nâng cao`)** | Nhóm `Local AI & Pin` (gồm cả `Tự tắt Local AI khi quá nhiệt dGPU kéo dài`) và nhóm `Đánh thức AI Classifier` đều thu gọn mặc định trong tiêu đề tùy chọn. | Mở sẵn để chỉnh `thermal_auto_stop_ai`, idle timeout, battery rule, OOM guard 2 giai đoạn và ngưỡng đánh thức AI Classifier. |
| **Daemon / `SELF_SHED` nền** | Không đụng tới tiến trình AI và không tự gọi Classifier nền (`WakeAiClassify` bị bỏ qua hoàn toàn). Nếu gọi trực tiếp IPC `trigger_ai_classify` / `storage_ai_analyze`, daemon trả sớm `{started: false}` mà không spawn thread hay bắn thông báo Tray (trên UI, các nút tương ứng đã bị ẩn/khóa nên không gây toast lỗi; gọi thẳng qua IPC sẽ nhận toast báo chưa bật Classifier). | Bảo vệ PID AI / Classifier khỏi `EmptyWorkingSet` và EcoQoS, tách `ai_vram_mb` vs `non_ai_vram_mb`, áp dụng OOM guard 2 giai đoạn (`ai_emergency_ram_free_gb`, `ai_emergency_ram_sustain_sec`), miễn nhiễm `SELF_SHED` trong `AI Work` và chỉ tự dừng AI do Control Local quản lý. |

- **Lưu ý trạng thái Classifier:** Việc chỉ thêm model chat/code hoặc script (mà không bật Classifier) sẽ mở Chế độ đầy đủ ở Tab 3, nhưng **vẫn giữ tắt** thanh thử `Phân loại AI` ở Tab 3 và nút `Phân tích mục lạ bằng AI` ở Tab 4 cho đến khi bật đủ `enabled`, `llama_server_exe`, và `classifier.model_path`.
- **Quay về Chế độ gọn:** Xóa hết profile/extension trong bảng Tab 3, mở `Cài đặt AI` rồi xóa trống cả `llama-server.exe` lẫn `Classifier .gguf` (và tắt nếu đang chạy). Khi lưu xong và không còn AI chạy ngoài, giao diện tự thu gọn lại.

### Tích hợp nhanh với Launcher ngoài (Ollama / LM Studio / llama.cpp CLI / Script riêng)

Nếu bạn đã có trình quản lý model riêng và chỉ muốn dùng Control Local để **chuẩn bị RAM thích ứng, chuyển chế độ `AI Work`, đo WDDM VRAM và bảo vệ tiến trình AI khỏi trim/EcoQoS**, bạn chỉ cần đặt 1 dòng trước lệnh khởi chạy model:

```powershell
# Ước lượng tự động theo dung lượng file .gguf (hỗ trợ cả model chia mảnh)
# Lưu ý: trong PowerShell hãy nối ống (| Out-String hoặc | ConvertFrom-Json) để chờ lệnh chạy xong và nhận JSON
$prep = & "ControlLocal.exe" --prep-ai --model-path "D:\Models\your-model.gguf" --mode ai_coding --power high_perf | ConvertFrom-Json

# Hoặc truyền trực tiếp số GB RAM model cần (phù hợp cho Ollama / LM Studio / mọi cỡ model)
$prep = & "ControlLocal.exe" --prep-ai --need-ram-gb 12 --mode ai_coding | ConvertFrom-Json

# Trong file .bat (cmd.exe), dùng chuyển hướng để chờ đồng bộ:
# ControlLocal.exe --prep-ai --need-ram-gb 12 --mode ai_coding > prep_result.json
```

- Lệnh trả về 1 dòng JSON gồm `action` (`skip` | `trim` | `deep`), `target_free_gb`, `ram_free_before_gb`, `ram_free_after_gb`, `freed_mb`, `standby_purged` và thoát ngay (`0` = thành công, `2` = daemon chưa chạy). Không áp dụng `high_perf` khi laptop đang chạy pin.
- Bạn cũng có thể gọi trực tiếp qua Named Pipe `\\.\pipe\ControlLocalIPC` với lệnh `prepare_for_ai` (hoặc `execute_action` -> `memory/prepare_for_ai`).

### Cách gắn GGUF model & script

1. **Via Dashboard Tab 3 (`GPU & Local AI`):** Click **`+ Thêm Model`**, **`+ Thêm Script`**, **`Quét AI`**, or **`Nhập JSON`** to integrate `llama-server.exe`, `.gguf` models (with multi-line `2048`-byte args flattened safely to spaces on save/launch, 4 presets, quick flag chips, and advanced `working_dir`/`stop_processes`/`cleanup_dirs`/`companions`), Ollama, or `.bat`/`.ps1` scripts. Every row supports **`Chạy`**, **`Sửa`**, **`Nhân bản`**, **`Xuất`**, and **`Xóa`** (with confirmation), automatically persisted to `config/ai_profiles.local.json`.
2. **Directly via `config/ai_profiles.local.json`** (gitignored — see schema template below; public `config/ai_profiles.json` ships empty so machines without Local AI stay uncluttered):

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
- Storage deletion (`SafetyGuard::is_path_safe_to_delete`) blocks drive roots, UNC/device paths, `..` traversal, symlinks/junctions, `%WINDIR%` (except `Temp`), `Program Files`, `ProgramData`, `%LOCALAPPDATA%\Programs`, `Packages`, `WindowsApps`, DPAPI `Protect`, `Credentials`, `Vault`, top-level personal roots (`Desktop`, `Documents`, `Downloads`, `Pictures`, `Videos`, `Music`, `AppData`, `OneDrive`), system/VM files (`pagefile.sys`, `hiberfil.sys`, `ntuser.dat`, `.vhdx`, `.vmdk`, `.vdi`), `.ssh`, `.gnupg`, `.aws`, `.git`, `.env`, Control Local's own folder, active running `.exe` binaries, and `user_pinned` app paths.
- `ControlLocal.exe --elevated` is strictly allowlisted and **READ-ONLY** for storage operations.

---

## License

Licensed under the **Apache License, Version 2.0**. See [LICENSE](LICENSE) for full terms.
