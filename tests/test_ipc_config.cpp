#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>

#define CL_CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL at line " << __LINE__ << ": " #expr "\n"; std::exit(1); } } while (0)

#include "common/config.hpp"
#include "common/ipc.hpp"
#include "common/types.hpp"
#include "common/win_utils.hpp"
#include "daemon/telemetry_win.hpp"

int main() {
    // 1. Frame encode/decode round-trip
    nlohmann::json msg = {{"cmd", "get_snapshot"}, {"payload", {{"k", 123}}}};
    std::vector<uint8_t> buf;
    CL_CHECK(cl::ipc::encode_frame(msg, buf));
    nlohmann::json decoded;
    CL_CHECK(cl::ipc::decode_frame(buf.data(), buf.size(), decoded));
    CL_CHECK(decoded["cmd"] == "get_snapshot");
    CL_CHECK(decoded["payload"]["k"] == 123);

    // Reject oversized/invalid frames
    uint32_t bad_len = cl::ipc::kMaxFrameBytes + 1;
    std::vector<uint8_t> bad_buf(sizeof(uint32_t), 0);
    std::memcpy(bad_buf.data(), &bad_len, sizeof(bad_len));
    CL_CHECK(!cl::ipc::decode_frame(bad_buf.data(), bad_buf.size(), decoded));

    // 2. Config bundle loads cleanly from project root (zero hardcoded SQL services by default)
    auto root = cl::win::project_root();
    auto cfg = cl::load_config_bundle(root);
    auto base_rules_json = cl::win::read_json_file(root / "config" / "rules.json");
    CL_CHECK(base_rules_json.has_value());
    auto base_rules = base_rules_json->get<cl::RulesConfig>();
    CL_CHECK(!base_rules.auto_calibrated);
    CL_CHECK(!cfg.allowlist.is_service_allowed("MSSQLSERVER"));
    CL_CHECK(!cfg.allowlist.is_service_allowed("WinDefend"));
    CL_CHECK(!cfg.actions.empty());
    CL_CHECK(!cfg.ai_rules_md.empty());
    CL_CHECK(!cfg.tool_grammar_gbnf.empty());
    CL_CHECK(!cfg.ai_profiles.profiles.empty() || !cfg.ai_profiles.extensions.empty());

    // 2b. Unified mode display names (wire strings unchanged)
    CL_CHECK(std::string(cl::mode_display_name(cl::OperatingMode::Auto)) == "Auto");
    CL_CHECK(std::string(cl::mode_display_name(cl::OperatingMode::Gaming)) == "Gaming");
    CL_CHECK(std::string(cl::mode_display_name(cl::OperatingMode::AiCoding)) == "AI Work");
    CL_CHECK(std::string(cl::mode_display_name(cl::OperatingMode::Eco)) == "Eco");
    CL_CHECK(std::string(cl::mode_display_name(cl::OperatingMode::ManualPause)) == "Manual");
    CL_CHECK(cl::to_string(cl::OperatingMode::AiCoding) == "ai_coding");
    CL_CHECK(cl::to_string(cl::OperatingMode::ManualPause) == "manual_pause");

    // 2c. Hardware auto-calibration across RAM/VRAM profiles
    const double ram_profiles[] = {8.0, 16.0, 24.0, 32.0, 64.0};
    const double vram_profiles[] = {0.0, 4096.0, 8192.0, 12288.0};
    for (double ram_gb : ram_profiles) {
        for (double vram_mb : vram_profiles) {
            auto cal = cl::calibrate_rules_for_hardware(base_rules, ram_gb, vram_mb);
            CL_CHECK(cal.auto_calibrated);
            CL_CHECK(cal.ram_warn_gb >= 4.0);
            CL_CHECK(cal.ram_warn_gb < cal.ram_critical_gb);
            CL_CHECK(cal.ram_critical_gb < ram_gb);
            CL_CHECK(cal.self_shed_ram_free_gb >= 1.5 && cal.self_shed_ram_free_gb <= 4.0);
            CL_CHECK(cal.wake_ai_min_ram_free_gb >= 3.0 && cal.wake_ai_min_ram_free_gb <= 8.0);
            if (vram_mb <= 500.0) {
                CL_CHECK(cal.wake_ai_min_vram_free_mb == 0.0);
            } else {
                CL_CHECK(cal.wake_ai_min_vram_free_mb >= 1500.0 && cal.wake_ai_min_vram_free_mb <= 4500.0);
            }
        }
    }
    auto c16 = cl::calibrate_rules_for_hardware(base_rules, 16.0, 4096.0);
    CL_CHECK(c16.ram_warn_gb == 11.0 && c16.ram_critical_gb == 14.0 && c16.wake_ai_min_vram_free_mb == 2700.0);
    auto c32 = cl::calibrate_rules_for_hardware(base_rules, 32.0, 12288.0);
    CL_CHECK(c32.ram_warn_gb == 22.5 && c32.ram_critical_gb == 28.0 && c32.wake_ai_min_vram_free_mb == 4500.0);
    // Round-trip new RulesConfig fields via JSON
    c16.hud_dock_edge = "right";
    c16.hud_pos_x = 1234;
    c16.hud_pos_y = 240;
    c16.onboarding_done = true;
    nlohmann::json rj = c16;
    auto c16_rt = rj.get<cl::RulesConfig>();
    CL_CHECK(c16_rt.auto_calibrated == true);
    CL_CHECK(c16_rt.ram_is_flex_dual == false);
    CL_CHECK(c16_rt.ram_dual_channel_limit_gb == 0.0);
    CL_CHECK(c16_rt.hud_dock_edge == "right");
    CL_CHECK(c16_rt.hud_pos_x == 1234);
    CL_CHECK(c16_rt.hud_pos_y == 240);
    CL_CHECK(c16_rt.onboarding_done == true);

    // 2d. Round-trip new TelemetrySnapshot fields via JSON
    cl::TelemetrySnapshot ts;
    ts.cpu_name = "Test CPU";
    ts.cpu_physical_cores = 6;
    ts.cpu_logical_cores = 12;
    ts.cpu_temp_c = 63.5;
    ts.cpu_temp_available = true;
    ts.gpu_name = "Test GPU";
    ts.has_battery = false;
    nlohmann::json tj = ts;
    auto ts_rt = tj.get<cl::TelemetrySnapshot>();
    CL_CHECK(ts_rt.cpu_name == "Test CPU");
    CL_CHECK(ts_rt.cpu_physical_cores == 6);
    CL_CHECK(ts_rt.cpu_logical_cores == 12);
    CL_CHECK(ts_rt.cpu_temp_c == 63.5);
    CL_CHECK(ts_rt.cpu_temp_available == true);
    CL_CHECK(ts_rt.gpu_name == "Test GPU");
    CL_CHECK(ts_rt.has_battery == false);

    // Missing optional fields keep defaults cleanly
    cl::TelemetrySnapshot ts_def = nlohmann::json::object().get<cl::TelemetrySnapshot>();
    CL_CHECK(ts_def.has_battery == true);
    CL_CHECK(ts_def.cpu_temp_available == false);
    CL_CHECK(ts_def.cpu_temp_c == 0.0);
    cl::RulesConfig rc_def = nlohmann::json::object().get<cl::RulesConfig>();
    CL_CHECK(rc_def.hud_dock_edge == "top");
    CL_CHECK(rc_def.hud_pos_x == -1);
    CL_CHECK(rc_def.hud_pos_y == -1);
    CL_CHECK(rc_def.onboarding_done == false);

    // 2e. Live WinTelemetry smoke test (lazy iGPU off & on) + GPU prefs single-read + autostart helper
    cl::WinTelemetry wt;
    CL_CHECK(wt.init());
    cl::TelemetrySnapshot live_snap;
    wt.poll_system(live_snap, 16.0, false);
    CL_CHECK(live_snap.cpu_logical_cores > 0);
    CL_CHECK(!live_snap.cpu_name.empty());
    CL_CHECK(live_snap.cpu_mhz > 0.0);
    CL_CHECK(!live_snap.disks.empty());
    CL_CHECK(live_snap.igpu_util_pct == 0.0);
    wt.poll_system(live_snap, 16.0, true);
    auto all_prefs = cl::win::load_all_user_gpu_prefs();
    (void)all_prefs;
    bool auto_state = cl::win::is_autostart_enabled();
    (void)auto_state;

    // 3. Live Named Pipe IPC round-trip + persistent keep-alive benchmark
    const wchar_t* test_pipe = L"\\\\.\\pipe\\ControlLocalIPC_UnitTest";
    cl::ipc::IpcServer server;
    CL_CHECK(server.start([](const std::string& cmd, const nlohmann::json& payload) {
        return nlohmann::json{{"ok", true}, {"error", ""}, {"data", {{"echo_cmd", cmd}, {"echo", payload}}}};
    }, test_pipe));

    cl::ipc::IpcClient client(test_pipe);
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i) {
        auto resp = client.send_request("ping", {{"val", i}}, 2000);
        CL_CHECK(resp["ok"] == true);
        CL_CHECK(resp["data"]["echo_cmd"] == "ping");
        CL_CHECK(resp["data"]["echo"]["val"] == i);
    }
    auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    CL_CHECK(elapsed_ms < 500);
    // Stop while keep-alive client is still open to verify non-blocking shutdown
    auto stop_t0 = std::chrono::steady_clock::now();
    server.stop();
    auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - stop_t0).count();
    CL_CHECK(stop_ms < 500);

    // 4. Canonical path normalization
    CL_CHECK(cl::win::canonical_path("\"D:/Games//SampleGame/Game.EXE\" ") == "d:\\games\\samplegame\\game.exe");

    std::cout << "test_ipc_config: PASS\n";
    return 0;
}
