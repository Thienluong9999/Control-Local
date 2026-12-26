#include <cmath>
#include <cstdlib>
#include <iostream>

#define CL_CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL at line " << __LINE__ << ": " #expr "\n"; std::exit(1); } } while (0)

#include "daemon/fps_metrics.hpp"

namespace {

bool approx(double a, double b, double tol) {
    return std::fabs(a - b) <= tol;
}

void feed_frames(cl::FpsMetricsEngine& eng,
                 uint32_t pid,
                 cl::FpsSourceKind src,
                 int count,
                 double dt_ms,
                 int64_t& qpc_ticks,
                 int64_t qpc_freq,
                 int64_t& now_ms) {
    int64_t step_ticks = static_cast<int64_t>(std::llround(dt_ms * static_cast<double>(qpc_freq) / 1000.0));
    for (int i = 0; i < count; ++i) {
        qpc_ticks += step_ticks;
        now_ms += static_cast<int64_t>(std::llround(dt_ms));
        eng.on_present(pid, src, qpc_ticks, qpc_freq, now_ms);
    }
}

void test_steady_60_and_144() {
    constexpr int64_t kFreq = 10'000'000;
    cl::FpsMetricsEngine eng(9999);
    eng.set_foreground_hint(100, "SampleGame.exe");

    int64_t qpc = kFreq;
    int64_t now_ms = 1000;
    eng.on_present(100, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    feed_frames(eng, 100, cl::FpsSourceKind::Dxgi, 10, 1000.0 / 60.0, qpc, kFreq, now_ms);
    auto s_short = eng.snapshot(now_ms);
    CL_CHECK(s_short.active);
    CL_CHECK(s_short.target_pid == 100);
    CL_CHECK(s_short.target_name == "SampleGame.exe");
    CL_CHECK(s_short.api_tag == "DXGI");
    CL_CHECK(approx(s_short.fps, 60.0, 0.5));
    CL_CHECK(s_short.low_1pct_fps == 0.0); // < 20 frames

    feed_frames(eng, 100, cl::FpsSourceKind::Dxgi, 50, 1000.0 / 60.0, qpc, kFreq, now_ms);
    auto s60 = eng.snapshot(now_ms);
    CL_CHECK(approx(s60.fps, 60.0, 0.5));
    CL_CHECK(approx(s60.frametime_ms, 16.667, 0.3));
    CL_CHECK(approx(s60.avg_fps, 60.0, 0.5));
    CL_CHECK(approx(s60.low_1pct_fps, 60.0, 0.5));

    // Target PID switch auto-resets session stats
    eng.set_foreground_hint(200, "FastGame.exe");
    eng.on_present(200, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    feed_frames(eng, 200, cl::FpsSourceKind::Dxgi, 100, 1000.0 / 144.0, qpc, kFreq, now_ms);
    auto s144 = eng.snapshot(now_ms);
    CL_CHECK(s144.target_pid == 200);
    CL_CHECK(approx(s144.fps, 144.0, 1.0));
    CL_CHECK(approx(s144.frametime_ms, 1000.0 / 144.0, 0.25));
    CL_CHECK(approx(s144.avg_fps, 144.0, 1.0));
    CL_CHECK(approx(s144.low_1pct_fps, 144.0, 1.0));

    eng.reset_session();
    CL_CHECK(!eng.snapshot(now_ms).active);
}

void test_stutter_low_1pct_and_peak_graph() {
    constexpr int64_t kFreq = 10'000'000;
    cl::FpsMetricsEngine eng(9999);
    eng.set_foreground_hint(300, "StutterGame.exe");

    int64_t qpc = kFreq;
    int64_t now_ms = 5000;
    eng.on_present(300, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    feed_frames(eng, 300, cl::FpsSourceKind::Dxgi, 99, 10.0, qpc, kFreq, now_ms);
    // Single 50ms spike -> 1 of 100 frames is 50ms -> 1% low = 20 FPS
    feed_frames(eng, 300, cl::FpsSourceKind::Dxgi, 1, 50.0, qpc, kFreq, now_ms);

    auto s = eng.snapshot(now_ms);
    CL_CHECK(s.active);
    CL_CHECK(approx(s.raw_frametime_ms, 50.0, 0.1));
    CL_CHECK(approx(s.low_1pct_fps, 20.0, 0.2));
    CL_CHECK(approx(s.low_01pct_fps, 20.0, 0.2));
    CL_CHECK(!s.graph_frametimes_ms.empty());
    bool found_spike = false;
    bool found_min_fps = false;
    for (size_t i = 0; i < s.graph_frametimes_ms.size(); ++i) {
        if (s.graph_frametimes_ms[i] >= 49.0f) found_spike = true;
        if (s.graph_fps[i] <= 20.5f) found_min_fps = true;
    }
    CL_CHECK(found_spike);
    CL_CHECK(found_min_fps);

    // Push past 96 buckets (96 * 50ms = 4800ms) to verify bucket cap
    feed_frames(eng, 300, cl::FpsSourceKind::Dxgi, 600, 10.0, qpc, kFreq, now_ms);
    auto scap = eng.snapshot(now_ms);
    CL_CHECK(scap.graph_frametimes_ms.size() == 96);
    CL_CHECK(scap.graph_fps.size() == 96);
}

void test_low_01pct_accuracy() {
    constexpr int64_t kFreq = 10'000'000;
    cl::FpsMetricsEngine eng(9999);
    eng.set_foreground_hint(350, "SpikeGame.exe");

    int64_t qpc = kFreq;
    int64_t now_ms = 2000;
    eng.on_present(350, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    feed_frames(eng, 350, cl::FpsSourceKind::Dxgi, 49, 10.0, qpc, kFreq, now_ms);
    CL_CHECK(eng.snapshot(now_ms).low_01pct_fps == 0.0); // < 50 frames

    // 999 steady 10ms frames + 1 single 80ms spike = 1000 frames -> 0.1% low = 12.5 FPS
    feed_frames(eng, 350, cl::FpsSourceKind::Dxgi, 950, 10.0, qpc, kFreq, now_ms);
    feed_frames(eng, 350, cl::FpsSourceKind::Dxgi, 1, 80.0, qpc, kFreq, now_ms);
    auto s = eng.snapshot(now_ms);
    CL_CHECK(s.active);
    CL_CHECK(approx(s.low_01pct_fps, 12.5, 0.2));
    // 1% low averages slowest 10 frames (1x80ms + 9x10ms = 170ms / 10 = 17ms -> ~58.8 FPS)
    CL_CHECK(approx(s.low_1pct_fps, 1000.0 / 17.0, 0.5));
}

void test_gap_filter_timeout_and_shell_ignore() {
    constexpr int64_t kFreq = 10'000'000;
    cl::FpsMetricsEngine eng(777);

    // Ignore self_pid and system shell
    int64_t qpc = kFreq;
    int64_t now_ms = 1000;
    eng.on_present(777, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    feed_frames(eng, 777, cl::FpsSourceKind::Dxgi, 5, 16.0, qpc, kFreq, now_ms);
    CL_CHECK(!eng.snapshot(now_ms).active);

    eng.set_foreground_hint(888, "dwm.exe");
    eng.on_present(888, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    feed_frames(eng, 888, cl::FpsSourceKind::Dxgi, 5, 16.0, qpc, kFreq, now_ms);
    CL_CHECK(!eng.snapshot(now_ms).active);

    // Valid game with <0.1ms and >2000ms outliers ignored
    eng.set_foreground_hint(400, "Game.exe");
    eng.on_present(400, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    feed_frames(eng, 400, cl::FpsSourceKind::Dxgi, 20, 16.0, qpc, kFreq, now_ms);
    auto before = eng.snapshot(now_ms);
    CL_CHECK(approx(before.avg_fps, 62.5, 0.5));

    // Tiny duplicate (<0.1ms)
    qpc += kFreq / 20000; // 0.05 ms
    eng.on_present(400, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    // Alt-tab pause (2500ms)
    qpc += kFreq * 5 / 2;
    now_ms += 2500;
    eng.on_present(400, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    feed_frames(eng, 400, cl::FpsSourceKind::Dxgi, 10, 16.0, qpc, kFreq, now_ms);

    auto after = eng.snapshot(now_ms);
    CL_CHECK(approx(after.avg_fps, 62.5, 0.5));
    // Target name persists during a brief alt-tab while the game keeps presenting
    eng.set_foreground_hint(888, "explorer.exe");
    feed_frames(eng, 400, cl::FpsSourceKind::Dxgi, 2, 16.0, qpc, kFreq, now_ms);
    CL_CHECK(eng.snapshot(now_ms).target_name == "Game.exe");
    // Inactive after >3000ms without presents
    CL_CHECK(!eng.snapshot(now_ms + 3001).active);
}

void test_source_dedup() {
    constexpr int64_t kFreq = 10'000'000;
    cl::FpsMetricsEngine eng(9999);
    eng.set_foreground_hint(500, "DedupGame.exe");

    int64_t qpc = kFreq;
    int64_t now_ms = 1000;
    // Start with lower-priority DxgKrnl, then upgrade to D3D9, then DXGI
    eng.on_present(500, cl::FpsSourceKind::DxgKrnl, qpc, kFreq, now_ms);
    feed_frames(eng, 500, cl::FpsSourceKind::DxgKrnl, 5, 16.0, qpc, kFreq, now_ms);
    CL_CHECK(eng.snapshot(now_ms).api_tag == "OGL/VK");

    qpc += kFreq / 100;
    now_ms += 10;
    eng.on_present(500, cl::FpsSourceKind::D3D9, qpc, kFreq, now_ms);
    feed_frames(eng, 500, cl::FpsSourceKind::D3D9, 5, 16.0, qpc, kFreq, now_ms);
    CL_CHECK(eng.snapshot(now_ms).api_tag == "D3D9");

    // Lower-priority DxgKrnl arriving within 2s must be ignored
    for (int i = 0; i < 10; ++i) {
        eng.on_present(500, cl::FpsSourceKind::DxgKrnl, qpc + i * 10000, kFreq, now_ms + i);
    }
    CL_CHECK(eng.snapshot(now_ms + 10).api_tag == "D3D9");

    // Upgrade to DXGI and interleave D3D9 + DxgKrnl duplicates
    qpc += kFreq / 100;
    now_ms += 10;
    eng.on_present(500, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
    for (int i = 0; i < 20; ++i) {
        qpc += static_cast<int64_t>(std::llround(16.6667 * static_cast<double>(kFreq) / 1000.0));
        now_ms += 17;
        eng.on_present(500, cl::FpsSourceKind::Dxgi, qpc, kFreq, now_ms);
        eng.on_present(500, cl::FpsSourceKind::D3D9, qpc + 5000, kFreq, now_ms);
        eng.on_present(500, cl::FpsSourceKind::DxgKrnl, qpc + 8000, kFreq, now_ms);
    }
    auto s = eng.snapshot(now_ms);
    CL_CHECK(s.api_tag == "DXGI");
    CL_CHECK(approx(s.fps, 60.0, 1.0));

    // After >2s without DXGI, fallback to DxgKrnl is allowed
    now_ms += 2500;
    qpc += static_cast<int64_t>(2.5 * static_cast<double>(kFreq));
    eng.on_present(500, cl::FpsSourceKind::DxgKrnl, qpc, kFreq, now_ms);
    feed_frames(eng, 500, cl::FpsSourceKind::DxgKrnl, 5, 16.6667, qpc, kFreq, now_ms);
    CL_CHECK(eng.snapshot(now_ms).api_tag == "OGL/VK");
}

void test_game_activity_detector() {
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("chrome.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("msedge.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("firefox.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("code.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("vlc.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("explorer.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("discord.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("controllocal.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("windowsterminal.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("steam.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("steamwebhelper.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("riotclientux.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("epicgameslauncher.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("battle.net.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("antigravity.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("obs64.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("zalo.exe"));
    CL_CHECK(cl::GameActivityDetector::is_excluded_non_game("telegram.exe"));
    CL_CHECK(!cl::GameActivityDetector::is_excluded_non_game("samplegame.exe"));

    cl::GameActivityDetector det;
    // Excluded apps never trigger even in fullscreen with VRAM or Gaming mode
    cl::GameDetectInput excl;
    excl.now_ms = 0;
    excl.mode = cl::OperatingMode::Gaming;
    excl.fg_name = "chrome.exe";
    excl.is_fullscreen = true;
    excl.nvml_available = true;
    excl.fg_vram_mb = 2048.0;
    excl.rtx_gpu_util_pct = 90.0;
    CL_CHECK(!det.update(excl));
    excl.now_ms = 5000;
    CL_CHECK(!det.update(excl));

    // Gaming mode on empty desktop or launchers MUST return false
    for (const char* non_game : {"", "steam.exe", "riotclientux.exe", "antigravity.exe"}) {
        cl::GameDetectInput ng;
        ng.now_ms = 1000;
        ng.mode = cl::OperatingMode::Gaming;
        ng.fg_name = non_game;
        ng.etw_fg_active = true;
        ng.is_fullscreen = true;
        CL_CHECK(!det.update(ng));
    }

    // Gaming mode without any real 3D signal MUST return false even for unknown exe
    cl::GameDetectInput no3d;
    no3d.now_ms = 1000;
    no3d.mode = cl::OperatingMode::Gaming;
    no3d.fg_name = "PlainApp.exe";
    CL_CHECK(!det.update(no3d));

    // Gaming mode enters instantly for real game with 3D signal and tracks PID
    cl::GameDetectInput gm;
    gm.now_ms = 1000;
    gm.mode = cl::OperatingMode::Gaming;
    gm.fg_pid = 4242;
    gm.fg_name = "MyGame.exe";
    gm.etw_fg_active = true;
    CL_CHECK(det.update(gm));
    CL_CHECK(det.tracked_game_pid() == 4242);
    CL_CHECK(!det.last_update_exited_process());

    // Process terminated -> instant 0ms exit with last_update_exited_process() == true
    cl::GameDetectInput dead;
    dead.now_ms = 1100;
    dead.mode = cl::OperatingMode::Gaming;
    dead.fg_name = "";
    dead.tracked_game_alive = false;
    dead.exit_sustain_ms = 5000;
    CL_CHECK(!det.update(dead));
    CL_CHECK(det.last_update_exited_process());
    CL_CHECK(det.tracked_game_pid() == 0);

    // Next update clears exited flag
    dead.now_ms = 1200;
    CL_CHECK(!det.update(dead));
    CL_CHECK(!det.last_update_exited_process());

    det.reset();
    CL_CHECK(!det.in_game());
    CL_CHECK(det.tracked_game_pid() == 0);
    CL_CHECK(!det.last_update_exited_process());

    // Enter hysteresis: 1500ms sustained true
    cl::GameDetectInput gi;
    gi.now_ms = 1000;
    gi.fg_pid = 5151;
    gi.fg_name = "UnknownApp3D.exe";
    gi.nvml_available = true;
    gi.fg_vram_mb = 512.0;
    gi.rtx_gpu_util_pct = 55.0;
    CL_CHECK(!det.update(gi));
    gi.now_ms = 2499;
    CL_CHECK(!det.update(gi));
    gi.now_ms = 2500;
    CL_CHECK(det.update(gi));
    CL_CHECK(det.tracked_game_pid() == 5151);

    // Exit hysteresis with tracked_game_alive = true honors exit_sustain_ms (default 3000ms)
    cl::GameDetectInput desktop;
    desktop.now_ms = 3000;
    desktop.fg_name = "explorer.exe";
    desktop.tracked_game_alive = true;
    desktop.exit_sustain_ms = 3000;
    CL_CHECK(det.update(desktop));
    desktop.now_ms = 5999;
    CL_CHECK(det.update(desktop));
    desktop.now_ms = 6000;
    CL_CHECK(!det.update(desktop));
    CL_CHECK(!det.last_update_exited_process());
    CL_CHECK(det.tracked_game_pid() == 0);

    // iGPU fullscreen triggers for non-excluded app after 1500ms
    cl::GameDetectInput igpu;
    igpu.now_ms = 10000;
    igpu.fg_pid = 6161;
    igpu.fg_name = "Indie2D.exe";
    igpu.nvml_available = false;
    igpu.is_fullscreen = true;
    CL_CHECK(!det.update(igpu));
    igpu.now_ms = 11500;
    CL_CHECK(det.update(igpu));

    // Custom exit_sustain_ms = 5000ms + brief false cancels exit timer
    desktop.now_ms = 12000;
    desktop.exit_sustain_ms = 5000;
    CL_CHECK(det.update(desktop));
    igpu.now_ms = 13000;
    CL_CHECK(det.update(igpu));
    desktop.now_ms = 14000;
    CL_CHECK(det.update(desktop));
    desktop.now_ms = 18999;
    CL_CHECK(det.update(desktop));
    desktop.now_ms = 19000;
    CL_CHECK(!det.update(desktop));
}

} // namespace

int main() {
    test_steady_60_and_144();
    test_stutter_low_1pct_and_peak_graph();
    test_low_01pct_accuracy();
    test_gap_filter_timeout_and_shell_ignore();
    test_source_dedup();
    test_game_activity_detector();
    std::cout << "test_fps_metrics: PASS\n";
    return 0;
}
