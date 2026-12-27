#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#include <atomic>
#include <mutex>
#include <string>

namespace cl {

namespace {

class ThermalGuardController final : public IHwController {
public:
    explicit ThermalGuardController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "thermal"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"thermal", "check_thermal", SafetyTier::Tier0Auto, "Evaluate dGPU thermal state and sustain timer"},
            {"thermal", "thermal_protect", SafetyTier::Tier1AutoNotify, "Flag thermal alert and optionally stop Local AI"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        if (!ctx_ || !ctx_->get_telemetry || !ctx_->get_rules) {
            return {false, false, "", "Thermal controller missing callbacks", ""};
        }
        auto snap = ctx_->get_telemetry();
        auto rules = ctx_->get_rules();

        if (req.action == "check_thermal") {
            bool hot = snap.nvml_available && snap.ai_running && snap.rtx_temp_c >= rules.thermal_warn_c;
            int64_t now = win::now_epoch_ms();
            int64_t elapsed_sec = 0;
            bool trigger = false;
            {
                std::lock_guard<std::mutex> lk(mtx_);
                if (hot) {
                    if (hot_since_ms_ == 0) hot_since_ms_ = now;
                    elapsed_sec = (now - hot_since_ms_) / 1000;
                    trigger = elapsed_sec >= rules.thermal_sustain_sec;
                } else {
                    hot_since_ms_ = 0;
                }
            }
            nlohmann::json res = {
                {"rtx_temp_c", snap.rtx_temp_c},
                {"ai_running", snap.ai_running},
                {"sustain_sec", elapsed_sec},
                {"alert", trigger}
            };
            return {true, false, "", res.dump(), ""};
        }

        if (req.action == "thermal_protect") {
            std::string msg = "Thermal alert: RTX " + std::to_string(static_cast<int>(snap.rtx_temp_c)) +
                              "C while Local AI active";
            if (ctx_->notify_alert) ctx_->notify_alert(msg);
            if (rules.thermal_auto_stop_ai && snap.ai_managed_running) {
                std::string summary;
                bool stopped_ok = stop_managed_local_ai(&summary);
                return {stopped_ok, false, "", msg + " — auto-stopped managed Local AI (" + summary + ")", ""};
            }
            if (snap.ai_running && !snap.ai_managed_running) {
                return {true, false, "", msg + " (external AI left untouched)", ""};
            }
            return {true, false, "", msg + " (auto-stop disabled)", ""};
        }

        return {false, false, "", "Unknown thermal action: " + req.action, ""};
    }

    ActionResult rollback(const std::string&) override {
        return {true, false, "", "Thermal guard is stateless", ""};
    }

private:
    std::shared_ptr<ControllerContext> ctx_;
    std::mutex mtx_;
    int64_t hot_since_ms_ = 0;
};

} // namespace

std::unique_ptr<IHwController> make_thermal_guard_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<ThermalGuardController>(std::move(ctx));
}

} // namespace cl
