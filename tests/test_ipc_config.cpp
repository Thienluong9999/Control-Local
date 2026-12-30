#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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

    // Public generic config/ai_profiles.json starts empty (optional Local AI)
    auto base_ai_json = cl::win::read_json_file(root / "config" / "ai_profiles.json");
    CL_CHECK(base_ai_json.has_value());
    auto base_ai = base_ai_json->get<cl::AiProfilesConfig>();
    CL_CHECK(base_ai.profiles.empty());
    CL_CHECK(base_ai.extensions.empty());
    CL_CHECK(!base_ai.classifier.enabled);

    // Optional Local AI visibility helpers, port parser, and split GGUF shard filter
    {
        cl::TelemetrySnapshot empty_snap;
        cl::AiClassifierConfig default_cls;
        CL_CHECK(!default_cls.enabled);
        CL_CHECK(!cl::is_local_ai_configured(base_ai, empty_snap));
        CL_CHECK(!cl::is_ai_classifier_ready(base_ai));

        cl::AiProfilesConfig stale_enabled = base_ai;
        stale_enabled.classifier.enabled = true;
        CL_CHECK(!cl::is_local_ai_configured(stale_enabled, empty_snap));
        CL_CHECK(!cl::is_ai_classifier_ready(stale_enabled));

        cl::AiProfilesConfig ws_only = base_ai;
        ws_only.llama_server_exe = "   \t\r\n ";
        ws_only.classifier.model_path = "   ";
        ws_only.classifier.enabled = true;
        CL_CHECK(!cl::is_local_ai_configured(ws_only, empty_snap));
        CL_CHECK(!cl::is_ai_classifier_ready(ws_only));
        CL_CHECK(cl::trim_ascii_ws(" \t abc \r\n ") == "abc");
        CL_CHECK(!cl::has_non_ws(" \t\r\n "));
        CL_CHECK(cl::has_non_ws(" x "));

        cl::TelemetrySnapshot ext_snap;
        ext_snap.ai_running = true;
        CL_CHECK(cl::is_local_ai_configured(base_ai, ext_snap));

        cl::AiProfilesConfig with_engine = base_ai;
        with_engine.llama_server_exe = "C:\\ai\\llama-server.exe";
        CL_CHECK(cl::is_local_ai_configured(with_engine, empty_snap));
        CL_CHECK(!cl::is_ai_classifier_ready(with_engine));

        with_engine.classifier.model_path = "C:\\ai\\cls.gguf";
        CL_CHECK(!cl::is_ai_classifier_ready(with_engine));
        with_engine.classifier.enabled = true;
        CL_CHECK(cl::is_ai_classifier_ready(with_engine));

        cl::AiProfilesConfig with_profile = base_ai;
        cl::AiProfileEntry pe;
        pe.id = "m1";
        pe.name = "Model 1";
        with_profile.profiles.push_back(pe);
        CL_CHECK(cl::is_local_ai_configured(with_profile, empty_snap));

        CL_CHECK(cl::parse_port_from_args("--host 127.0.0.1 --port 8080 -ngl 99") == 8080);
        CL_CHECK(cl::parse_port_from_args("--port=8081 --embeddings") == 8081);
        CL_CHECK(cl::parse_port_from_args("-p 8090") == 8090);
        CL_CHECK(cl::parse_port_from_args("--host 127.0.0.1\r\n--port 8080\n-ngl 99") == 8080);
        CL_CHECK(cl::parse_port_from_args("--port=8082\n-c 8192") == 8082);
        CL_CHECK(cl::parse_port_from_args("-p\n8091") == 8091);
        CL_CHECK(cl::parse_port_from_args("--port \"8083\"") == 8083);
        CL_CHECK(cl::parse_port_from_args("--port=\"8084\" -c 4096") == 8084);
        CL_CHECK(cl::parse_port_from_args("-p '8085'") == 8085);
        CL_CHECK(cl::parse_port_from_args("--port \"8086") == 0);
        CL_CHECK(cl::parse_port_from_args("--port 8086\"") == 0);
        CL_CHECK(cl::parse_port_from_args("--port \"8086abc\"") == 0);
        CL_CHECK(cl::parse_port_from_args("--host 127.0.0.1 --port 99999") == 0);
        CL_CHECK(cl::parse_port_from_args("--host 127.0.0.1 -c 8192") == 0);
        CL_CHECK(cl::parse_port_from_args("--port 8080abc") == 0);

        CL_CHECK(cl::flatten_args_whitespace("  --host 127.0.0.1\r\n--port 8080\n\t -ngl 99  ") ==
                 "--host 127.0.0.1 --port 8080 -ngl 99");
        CL_CHECK(cl::flatten_args_whitespace(" \r\n\t ").empty());

        CL_CHECK(!cl::is_secondary_gguf_shard("model-Q4_K_M.gguf"));
        CL_CHECK(!cl::is_secondary_gguf_shard("Qwen-00001-of-00002.gguf"));
        CL_CHECK(cl::is_secondary_gguf_shard("Qwen-00002-of-00002.gguf"));
        CL_CHECK(cl::is_secondary_gguf_shard("Qwen-00003-OF-00005.GGUF"));
        CL_CHECK(!cl::is_secondary_gguf_shard("Qwen-00001-of-00001.gguf"));

        // Adaptive AI RAM prep planning across diverse machines and model sizes (v1.5.3)
        {
            // 16 GB machine + small 4B model (3.0 GB GGUF) with 4 GB VRAM free -> tiny host RAM needed -> skip when 8 GB free
            auto p_small_ok = cl::compute_ai_prep_plan(16.0, 8.0, 4096.0, 3.5, 0.0, 3.0, true, true);
            CL_CHECK(p_small_ok.source == "gguf_size");
            CL_CHECK(p_small_ok.level == 0);
            CL_CHECK(p_small_ok.target_free_gb <= 4.0);

            // 16 GB machine + small 4B model when only 1.5 GB free -> trim/deep
            auto p_small_low = cl::compute_ai_prep_plan(16.0, 1.5, 4096.0, 3.5, 0.0, 3.0, false, true);
            CL_CHECK(p_small_low.level == 1);

            // 24 GB machine + large 35B MoE model (16.0 GB GGUF) with 4 GB VRAM free -> needs ~16 GB -> deep when 10 GB free & elevated
            auto p_moe = cl::compute_ai_prep_plan(24.0, 10.0, 4096.0, 5.0, 0.0, 16.0, true, true);
            CL_CHECK(p_moe.source == "gguf_size");
            CL_CHECK(p_moe.target_free_gb > 14.0 && p_moe.target_free_gb <= 19.2);
            CL_CHECK(p_moe.level == 2);

            // 64 GB workstation + 70B model (42.0 GB explicit) when 28 GB free -> MUST NOT skip (no hardcoded 12 GB blindspot)
            auto p_70b = cl::compute_ai_prep_plan(64.0, 28.0, 12288.0, 8.0, 42.0, 0.0, true, true);
            CL_CHECK(p_70b.source == "explicit");
            CL_CHECK(p_70b.target_free_gb > 42.0 && p_70b.target_free_gb <= 51.2);
            CL_CHECK(p_70b.level == 2);

            // 8 GB machine cap: target never exceeds 80% total RAM (6.4 GB)
            auto p_8g = cl::compute_ai_prep_plan(8.0, 2.0, 0.0, 3.0, 12.0, 0.0, false, false);
            CL_CHECK(p_8g.target_free_gb <= 6.41);
            CL_CHECK(p_8g.level == 1);

            // Hardware default fallback (no model_path / no required_ram_gb)
            auto p_hw_skip = cl::compute_ai_prep_plan(32.0, 22.0, 8192.0, 7.0, 0.0, 0.0, false, true);
            CL_CHECK(p_hw_skip.source == "hardware_default");
            CL_CHECK(p_hw_skip.level == 0);

            // Split GGUF shard size estimation
            const auto shard_dir = std::filesystem::temp_directory_path() / "cl_test_gguf_shards";
            std::error_code sec;
            std::filesystem::remove_all(shard_dir, sec);
            std::filesystem::create_directories(shard_dir, sec);
            const auto s1 = shard_dir / "Demo-00001-of-00002.gguf";
            const auto s2 = shard_dir / "Demo-00002-of-00002.gguf";
            const auto single = shard_dir / "Single.gguf";
            {
                std::ofstream f1(s1, std::ios::binary);
                std::ofstream f2(s2, std::ios::binary);
                std::ofstream f3(single, std::ios::binary);
                std::string chunk(1024 * 1024, 'x'); // 1 MiB each
                f1.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                f2.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                f3.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
            }
            const double split_gb = cl::estimate_gguf_total_gb(cl::win::wide_to_utf8(s1.wstring()));
            const double single_gb = cl::estimate_gguf_total_gb(cl::win::wide_to_utf8(single.wstring()));
            CL_CHECK(split_gb > single_gb * 1.9 && split_gb < single_gb * 2.1);
            CL_CHECK(cl::estimate_gguf_total_gb(cl::win::wide_to_utf8(shard_dir.wstring())) == 0.0);
            std::filesystem::remove_all(shard_dir, sec);

            // RulesConfig ai_auto_prep_before_start round-trip + default
            cl::RulesConfig r_def = nlohmann::json::object().get<cl::RulesConfig>();
            CL_CHECK(r_def.ai_auto_prep_before_start == true);
            r_def.ai_auto_prep_before_start = false;
            cl::RulesConfig r_rt = nlohmann::json(r_def).get<cl::RulesConfig>();
            CL_CHECK(r_rt.ai_auto_prep_before_start == false);
        }

        // Config loader ignores directory decoys named *.local.json
        const auto decoy_root = std::filesystem::temp_directory_path() / "cl_test_config_decoy";
        std::error_code ec;
        std::filesystem::remove_all(decoy_root, ec);
        std::filesystem::create_directories(decoy_root / "config" / "rules.local.json", ec);
        std::filesystem::create_directories(decoy_root / "config" / "ai_profiles.local.json", ec);
        CL_CHECK(cl::win::write_json_file_atomic(
            decoy_root / "config" / "rules.json",
            nlohmann::json{{"ram_warn_gb", 12.5}}));
        CL_CHECK(cl::win::write_json_file_atomic(
            decoy_root / "config" / "ai_profiles.json",
            nlohmann::json{{"llama_server_exe", "fallback.exe"}, {"profiles", nlohmann::json::array()}, {"extensions", nlohmann::json::array()}}));
        auto decoy_rules = cl::load_rules_config(decoy_root);
        auto decoy_ai = cl::load_ai_profiles_config(decoy_root);
        CL_CHECK(std::abs(decoy_rules.ram_warn_gb - 12.5) < 0.01);
        CL_CHECK(decoy_ai.llama_server_exe == "fallback.exe");
        std::filesystem::remove_all(decoy_root, ec);
    }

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
            CL_CHECK(cal.self_shed_ram_free_gb >= 1.0 && cal.self_shed_ram_free_gb <= 2.5);
            if (ram_gb >= 12.0) {
                CL_CHECK(cal.self_shed_ram_free_gb < (ram_gb - cal.ram_critical_gb));
            } else {
                CL_CHECK(cal.self_shed_ram_free_gb <= (ram_gb - cal.ram_critical_gb));
            }
            CL_CHECK(cal.wake_ai_min_ram_free_gb >= 3.0 && cal.wake_ai_min_ram_free_gb <= 8.0);
            if (vram_mb <= 500.0) {
                CL_CHECK(cal.wake_ai_min_vram_free_mb == 0.0);
            } else {
                CL_CHECK(cal.wake_ai_min_vram_free_mb >= 1500.0 && cal.wake_ai_min_vram_free_mb <= 4500.0);
            }
        }
    }
    auto c237 = cl::calibrate_rules_for_hardware(base_rules, 23.71, 4096.0);
    CL_CHECK(c237.self_shed_ram_free_gb < (23.71 - c237.ram_critical_gb));
    auto c16 = cl::calibrate_rules_for_hardware(base_rules, 16.0, 4096.0);
    CL_CHECK(c16.ram_warn_gb == 11.0 && c16.ram_critical_gb == 14.0 && c16.wake_ai_min_vram_free_mb == 2700.0);
    auto c32 = cl::calibrate_rules_for_hardware(base_rules, 32.0, 12288.0);
    CL_CHECK(c32.ram_warn_gb == 22.5 && c32.ram_critical_gb == 28.0 && c32.wake_ai_min_vram_free_mb == 4500.0);

    // Partial JSON merge & omitted-key defaults for RulesConfig
    {
        cl::RulesConfig partial_defaults = nlohmann::json{{"ai_emergency_ram_sustain_sec", 7}}.get<cl::RulesConfig>();
        CL_CHECK(partial_defaults.ai_emergency_ram_sustain_sec == 7);
        CL_CHECK(partial_defaults.ai_emergency_ram_free_gb == 0.8);
        CL_CHECK(partial_defaults.poll_interval_normal_ms == 1000);
        CL_CHECK(partial_defaults.hud_dock_edge == "top");

        nlohmann::json merged = c237;
        merged["ram_is_flex_dual"] = true;
        merged["ram_dual_channel_limit_gb"] = 16.0;
        merged.merge_patch(nlohmann::json{{"ai_emergency_ram_sustain_sec", 9}});
        auto merged_rt = merged.get<cl::RulesConfig>();
        CL_CHECK(merged_rt.ai_emergency_ram_sustain_sec == 9);
        CL_CHECK(merged_rt.ram_is_flex_dual == true);
        CL_CHECK(merged_rt.ram_dual_channel_limit_gb == 16.0);
        CL_CHECK(merged_rt.ram_warn_gb == c237.ram_warn_gb);
        CL_CHECK(merged_rt.ram_critical_gb == c237.ram_critical_gb);
    }
    // Round-trip new RulesConfig fields via JSON
    c16.hud_dock_edge = "right";
    c16.hud_pos_x = 1234;
    c16.hud_pos_y = 240;
    c16.onboarding_done = true;
    c16.ai_emergency_ram_free_gb = 1.1;
    c16.ai_emergency_ram_sustain_sec = 9;
    nlohmann::json rj = c16;
    auto c16_rt = rj.get<cl::RulesConfig>();
    CL_CHECK(c16_rt.auto_calibrated == true);
    CL_CHECK(c16_rt.ram_is_flex_dual == false);
    CL_CHECK(c16_rt.ram_dual_channel_limit_gb == 0.0);
    CL_CHECK(c16_rt.hud_dock_edge == "right");
    CL_CHECK(c16_rt.hud_pos_x == 1234);
    CL_CHECK(c16_rt.hud_pos_y == 240);
    CL_CHECK(c16_rt.onboarding_done == true);
    CL_CHECK(c16_rt.ai_emergency_ram_free_gb == 1.1);
    CL_CHECK(c16_rt.ai_emergency_ram_sustain_sec == 9);

    // 2d. Round-trip new TelemetrySnapshot fields via JSON
    cl::TelemetrySnapshot ts;
    ts.cpu_name = "Test CPU";
    ts.cpu_physical_cores = 6;
    ts.cpu_logical_cores = 12;
    ts.cpu_temp_c = 63.5;
    ts.cpu_temp_available = true;
    ts.gpu_name = "Test GPU";
    ts.has_battery = false;
    ts.ai_managed_running = true;
    ts.ai_external_running = true;
    ts.ai_vram_mb = 3120.5;
    ts.non_ai_vram_mb = 480.25;
    ts.non_ai_gpu_contending = true;
    nlohmann::json tj = ts;
    auto ts_rt = tj.get<cl::TelemetrySnapshot>();
    CL_CHECK(ts_rt.cpu_name == "Test CPU");
    CL_CHECK(ts_rt.cpu_physical_cores == 6);
    CL_CHECK(ts_rt.cpu_logical_cores == 12);
    CL_CHECK(ts_rt.cpu_temp_c == 63.5);
    CL_CHECK(ts_rt.cpu_temp_available == true);
    CL_CHECK(ts_rt.gpu_name == "Test GPU");
    CL_CHECK(ts_rt.has_battery == false);
    CL_CHECK(ts_rt.ai_managed_running == true);
    CL_CHECK(ts_rt.ai_external_running == true);
    CL_CHECK(ts_rt.ai_vram_mb == 3120.5);
    CL_CHECK(ts_rt.non_ai_vram_mb == 480.25);
    CL_CHECK(ts_rt.non_ai_gpu_contending == true);

    // Missing optional fields keep defaults cleanly
    cl::TelemetrySnapshot ts_def = nlohmann::json::object().get<cl::TelemetrySnapshot>();
    CL_CHECK(ts_def.has_battery == true);
    CL_CHECK(ts_def.cpu_temp_available == false);
    CL_CHECK(ts_def.cpu_temp_c == 0.0);
    CL_CHECK(ts_def.ai_managed_running == false);
    CL_CHECK(ts_def.ai_external_running == false);
    CL_CHECK(ts_def.ai_vram_mb == 0.0);
    CL_CHECK(ts_def.non_ai_vram_mb == 0.0);
    CL_CHECK(ts_def.non_ai_gpu_contending == false);
    cl::RulesConfig rc_def = nlohmann::json::object().get<cl::RulesConfig>();
    CL_CHECK(rc_def.ai_emergency_ram_free_gb == 0.8);
    CL_CHECK(rc_def.ai_emergency_ram_sustain_sec == 5);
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
