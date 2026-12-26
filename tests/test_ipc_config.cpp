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
    CL_CHECK(rc_def.osd == cl::OsdConfig{});
    CL_CHECK(rc_def.osd.enabled == true);
    CL_CHECK(rc_def.osd.auto_reset_gaming_mode_on_exit == false);
    CL_CHECK(rc_def.osd.exit_delay_sec == 3);
    CL_CHECK(rc_def.osd.layout == "card");
    CL_CHECK(rc_def.osd.opacity_pct == 72);
    CL_CHECK(rc_def.osd.show_border == true);
    CL_CHECK(rc_def.osd.scale_pct == 100);
    CL_CHECK(rc_def.osd.refresh_hz == 4);
    CL_CHECK(rc_def.osd.graph_height_px == 34);
    CL_CHECK(rc_def.osd.theme == "modern");
    CL_CHECK(rc_def.osd.metrics.show_fps == true);
    CL_CHECK(rc_def.osd.metrics.show_low_01pct == false);
    CL_CHECK(rc_def.osd.metrics.show_gpu_util == false);
    CL_CHECK(rc_def.osd.metrics.show_gpu_power == false);
    CL_CHECK(rc_def.osd.metrics.show_gpu_clock == false);
    CL_CHECK(rc_def.osd.metrics.show_battery == false);
    CL_CHECK(rc_def.osd.metrics.show_time == false);

    // 2d2. Round-trip FpsTelemetry, OsdConfig, and OsdMetricsConfig
    cl::OsdConfig osd;
    osd.enabled = true;
    osd.auto_switch_on_game = false;
    osd.hide_mini_bar_in_game = false;
    osd.auto_reset_gaming_mode_on_exit = true;
    osd.exit_delay_sec = 6;
    osd.layout = "msi";
    osd.corner = "custom";
    osd.custom_x = 42;
    osd.custom_y = 84;
    osd.opacity_pct = 45;
    osd.show_border = false;
    osd.scale_pct = 120;
    osd.refresh_hz = 8;
    osd.graph_height_px = 48;
    osd.theme = "msi_classic";
    osd.graph_mode = "fps";
    osd.metrics.show_fps = true;
    osd.metrics.show_frametime = false;
    osd.metrics.show_low_01pct = true;
    osd.metrics.show_gpu_util = true;
    osd.metrics.show_gpu_temp = true;
    osd.metrics.show_gpu_vram = true;
    osd.metrics.show_gpu_power = true;
    osd.metrics.show_gpu_clock = false;
    osd.metrics.show_cpu_util = true;
    osd.metrics.show_cpu_temp = true;
    osd.metrics.show_cpu_clock = true;
    osd.metrics.show_ram = true;
    osd.metrics.show_battery = true;
    osd.metrics.show_time = true;

    cl::RulesConfig rc_osd = base_rules;
    rc_osd.osd = osd;
    nlohmann::json rc_osd_j = rc_osd;
    auto rc_osd_rt = rc_osd_j.get<cl::RulesConfig>();
    CL_CHECK(rc_osd_rt.osd == osd);

    // Legacy combined key backward compatibility
    nlohmann::json legacy_metrics = {{"show_gpu_power_clock", true}};
    auto legacy_rt = legacy_metrics.get<cl::OsdMetricsConfig>();
    CL_CHECK(legacy_rt.show_gpu_power == true);
    CL_CHECK(legacy_rt.show_gpu_clock == true);

    nlohmann::json split_metrics = {
        {"show_gpu_power_clock", true},
        {"show_gpu_power", false},
        {"show_gpu_clock", true}
    };
    auto split_rt = split_metrics.get<cl::OsdMetricsConfig>();
    CL_CHECK(split_rt.show_gpu_power == false);
    CL_CHECK(split_rt.show_gpu_clock == true);

    cl::TelemetrySnapshot ts_fps;
    ts_fps.fps.active = true;
    ts_fps.fps.etw_running = true;
    ts_fps.fps.needs_etw_permission = false;
    ts_fps.fps.game_detected = true;
    ts_fps.fps.target_pid = 4242;
    ts_fps.fps.target_name = "TestGame.exe";
    ts_fps.fps.api_tag = "DXGI";
    ts_fps.fps.fps = 143.7;
    ts_fps.fps.frametime_ms = 6.95;
    ts_fps.fps.raw_frametime_ms = 7.1;
    ts_fps.fps.avg_fps = 138.2;
    ts_fps.fps.low_1pct_fps = 112.4;
    ts_fps.fps.low_01pct_fps = 91.5;
    ts_fps.fps.graph_frametimes_ms = {6.8f, 7.1f, 16.9f};
    ts_fps.fps.graph_fps = {147.0f, 140.8f, 59.1f};
    nlohmann::json ts_fps_j = ts_fps;
    auto ts_fps_rt = ts_fps_j.get<cl::TelemetrySnapshot>();
    CL_CHECK(ts_fps_rt.fps.active == true);
    CL_CHECK(ts_fps_rt.fps.etw_running == true);
    CL_CHECK(ts_fps_rt.fps.game_detected == true);
    CL_CHECK(ts_fps_rt.fps.target_pid == 4242);
    CL_CHECK(ts_fps_rt.fps.target_name == "TestGame.exe");
    CL_CHECK(ts_fps_rt.fps.api_tag == "DXGI");
    CL_CHECK(ts_fps_rt.fps.fps == 143.7);
    CL_CHECK(ts_fps_rt.fps.frametime_ms == 6.95);
    CL_CHECK(ts_fps_rt.fps.raw_frametime_ms == 7.1);
    CL_CHECK(ts_fps_rt.fps.avg_fps == 138.2);
    CL_CHECK(ts_fps_rt.fps.low_1pct_fps == 112.4);
    CL_CHECK(ts_fps_rt.fps.low_01pct_fps == 91.5);
    CL_CHECK(ts_fps_rt.fps.graph_frametimes_ms.size() == 3);
    CL_CHECK(ts_fps_rt.fps.graph_fps.size() == 3);
    CL_CHECK(ts_fps_rt.fps.graph_frametimes_ms[2] == 16.9f);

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
