#include <cstdlib>
#include <filesystem>
#include <iostream>

#define CL_CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL at line " << __LINE__ << ": " #expr "\n"; std::exit(1); } } while (0)

#include "common/win_utils.hpp"
#include "daemon/tiny_ml.hpp"

static std::array<double, 16> make_vec(double ram_total,
                                       double vram_total,
                                       double ram_free,
                                       double vram_used,
                                       double gpu_util,
                                       double gpu_temp,
                                       double is_fs,
                                       double fg_cls,
                                       double unk_heavy,
                                       double ai_run,
                                       double ai_idle,
                                       double on_batt,
                                       double bg_heavy_ram,
                                       double manual) {
    double ram_used_pct = ((ram_total - ram_free) / ram_total) * 100.0;
    double vram_free = (vram_total > vram_used) ? (vram_total - vram_used) : 0.0;
    return {15.0, ram_used_pct, ram_free, 0.0, vram_used, vram_free, gpu_util, gpu_temp,
            is_fs, fg_cls, unk_heavy, ai_run, ai_idle, on_batt, bg_heavy_ram, manual};
}

int main() {
    auto root = cl::win::project_root();
    auto model_path = root / "config" / "gatekeeper_model.json";
    double ram_total = 16.0;
    double vram_total = 4096.0;
    if (auto mj = cl::win::read_json_file(model_path)) {
        ram_total = mj->value("calibrated_ram_gb", 16.0);
        vram_total = mj->value("calibrated_vram_mb", 4096.0);
    }
    const double ram_safe = (ram_total * 0.55 > 6.5) ? (ram_total * 0.55) : 6.5;
    const double vram_ai_used = (vram_total > 500.0) ? (vram_total * 0.65) : 0.0;

    cl::TinyGatekeeper ml;
    CL_CHECK(ml.load_model(model_path));
    CL_CHECK(ml.is_loaded());
    CL_CHECK(ml.num_trees() >= 16);
    CL_CHECK(ml.model_ram_bytes() < 100 * 1024);

    // 1. IDLE_NOOP
    auto d_idle = ml.predict(make_vec(ram_total, vram_total, ram_safe, 200, 8, 46, 0, 3, 0, 0, 0, 0, 0.2, 0));
    CL_CHECK(d_idle.predicted_class == cl::MlClass::IdleNoop);
    CL_CHECK(d_idle.inference_ms < 1.0);

    // 2. RULE_ACTION (AI idle 30 mins)
    auto d_rule = ml.predict(make_vec(ram_total, vram_total, ram_safe, vram_ai_used, 10, 58, 0, 3, 0, 1, 30, 0, 0.2, 0));
    CL_CHECK(d_rule.predicted_class == cl::MlClass::RuleAction);

    // 3. WAKE_AI_CLASSIFY (unknown heavy + headroom OK)
    auto d_wake = ml.predict(make_vec(ram_total, vram_total, ram_safe, 200, 12, 48, 0, 3, 1, 0, 0, 0, 0.1, 0));
    CL_CHECK(d_wake.predicted_class == cl::MlClass::WakeAiClassify);

    // 4. SELF_SHED (fullscreen game & critical RAM)
    auto d_shed_fs = ml.predict(make_vec(ram_total, vram_total, ram_safe, vram_ai_used, 75, 72, 1, 1, 0, 1, 0, 0, 0.2, 0));
    CL_CHECK(d_shed_fs.predicted_class == cl::MlClass::SelfShed);
    auto d_shed_ram = ml.predict(make_vec(ram_total, vram_total, 1.0, 200, 10, 50, 0, 3, 0, 0, 0, 0, 2.0, 0));
    CL_CHECK(d_shed_ram.predicted_class == cl::MlClass::SelfShed);

    // 5. Manual override keeps gatekeeper calm
    auto d_manual = ml.predict(make_vec(ram_total, vram_total, ram_safe, 200, 10, 48, 0, 3, 1, 0, 0, 0, 0.1, 1));
    CL_CHECK(d_manual.predicted_class == cl::MlClass::IdleNoop);

    std::cout << "test_tiny_ml: PASS (trees=" << ml.num_trees()
              << ", ram_bytes=" << ml.model_ram_bytes()
              << ", infer_ms=" << d_idle.inference_ms << ")\n";
    return 0;
}
