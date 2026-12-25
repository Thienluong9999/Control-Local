#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>

#define CL_CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL at line " << __LINE__ << ": " #expr "\n"; std::exit(1); } } while (0)

#include "daemon/app_profiler.hpp"

int main() {
    auto tmp_dir = std::filesystem::temp_directory_path() / "cl_test_profiler";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);
    auto path = tmp_dir / "app_profiles.json";

    cl::AppProfiler profiler(path);

    cl::TelemetrySnapshot snap;
    snap.timestamp_ms = 1000;
    snap.nvml_available = true;
    snap.rtx_gpu_util_pct = 80.0;
    snap.is_fullscreen = true;

    cl::ProcessInfo p;
    p.pid = 42;
    p.name = "DemoApp.exe";
    p.exe_path = "C:\\Apps\\DemoApp.exe";
    p.ram_mb = 1000.0;
    p.vram_mb = 500.0;
    p.cpu_pct = 20.0;
    p.is_foreground = true;

    profiler.observe_processes({p}, snap, 1.0);
    auto prof1 = profiler.get("c:/apps/demoapp.exe");
    CL_CHECK(prof1.has_value());
    CL_CHECK(std::abs(prof1->avg_ram_mb - 1000.0) < 0.01);
    CL_CHECK(prof1->peak_ram_mb == 1000.0);
    CL_CHECK(prof1->fullscreen_seen);
    CL_CHECK(prof1->launch_count == 1);
    CL_CHECK(!prof1->typical_hours.empty());

    // Second observation updates EMA smoothly and raises peak
    p.ram_mb = 2000.0;
    snap.timestamp_ms = 2000;
    profiler.observe_processes({p}, snap, 1.5);
    auto prof2 = profiler.get("C:\\APPS\\DEMOAPP.EXE");
    CL_CHECK(prof2.has_value());
    CL_CHECK(prof2->avg_ram_mb > 1000.0 && prof2->avg_ram_mb < 2000.0);
    CL_CHECK(prof2->peak_ram_mb == 2000.0);
    CL_CHECK(prof2->total_active_mins > 2.4);

    // Pin protects against non-user updates
    profiler.pin_app("C:\\Apps\\DemoApp.exe", 2, "keep_alive", "game");
    CL_CHECK(profiler.is_user_pinned("c:/apps/demoapp.exe"));
    std::string err;
    CL_CHECK(!profiler.set_bg_policy("C:\\Apps\\DemoApp.exe", "pause_on_heavy", "spark_ai", err));
    CL_CHECK(!profiler.set_category("C:\\Apps\\DemoApp.exe", "browser", "tiny_ml", err));
    CL_CHECK(profiler.set_bg_policy("C:\\Apps\\DemoApp.exe", "eco_trim", "user", err));

    // Persistence round-trip
    CL_CHECK(profiler.save());
    cl::AppProfiler reloaded(path);
    CL_CHECK(reloaded.load());
    CL_CHECK(reloaded.is_user_pinned("C:\\Apps\\DemoApp.exe"));
    CL_CHECK(reloaded.get_bg_policy("C:\\Apps\\DemoApp.exe") == "eco_trim");

    std::filesystem::remove_all(tmp_dir);
    std::cout << "test_app_profiler: PASS\n";
    return 0;
}
