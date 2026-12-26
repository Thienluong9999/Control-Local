#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>

namespace cl {

namespace {

std::string service_state_string(DWORD state) {
    switch (state) {
        case SERVICE_STOPPED: return "STOPPED";
        case SERVICE_START_PENDING: return "START_PENDING";
        case SERVICE_STOP_PENDING: return "STOP_PENDING";
        case SERVICE_RUNNING: return "RUNNING";
        case SERVICE_CONTINUE_PENDING: return "CONTINUE_PENDING";
        case SERVICE_PAUSE_PENDING: return "PAUSE_PENDING";
        case SERVICE_PAUSED: return "PAUSED";
        default: return "UNKNOWN";
    }
}

class ServiceController final : public IHwController {
public:
    explicit ServiceController(std::shared_ptr<ControllerContext> ctx) : ctx_(std::move(ctx)) {}

    std::string_view id() const override { return "service"; }

    std::vector<ActionSpec> supported_actions() const override {
        return {
            {"service", "start_service", SafetyTier::Tier1AutoNotify, "Start allowlisted service via ControlLocal.exe --elevated"},
            {"service", "stop_service", SafetyTier::Tier1AutoNotify, "Stop allowlisted service via ControlLocal.exe --elevated"},
            {"service", "query_services", SafetyTier::Tier0Auto, "Query status of allowlisted services"},
        };
    }

    ActionResult execute(const ActionRequest& req) override {
        if (req.action == "query_services") {
            SafetyAllowlist al = ctx_ ? ctx_->allowlist : SafetyAllowlist{};
            auto list = query_allowlisted_services(al);
            return {true, false, "", nlohmann::json(list).dump(), ""};
        }

        if (req.action == "start_service" || req.action == "stop_service") {
            std::string name = req.target.empty() ? json_param(req.params, "name", "") : req.target;
            if (!ctx_ || !ctx_->allowlist.is_service_allowed(name)) {
                return {false, false, "", "Blocked: service not in allowlist: " + name, ""};
            }
            if (!ctx_->run_elevated) {
                return {false, false, "", "Elevated helper runner not configured", ""};
            }
            std::string op = (req.action == "start_service") ? "start" : "stop";
            auto res = ctx_->run_elevated("service-control", {{"service", name}, {"op", op}});
            if (res.ok) {
                nlohmann::json rb = {
                    {"controller", "service"},
                    {"service", name},
                    {"prev_op", (op == "start") ? "stop" : "start"}
                };
                res.rollback_token = rb.dump();
            }
            return res;
        }

        return {false, false, "", "Unknown service action: " + req.action, ""};
    }

    ActionResult rollback(const std::string& rollback_token) override {
        try {
            auto j = nlohmann::json::parse(rollback_token);
            std::string name = json_param(j, "service", "");
            std::string prev_op = json_param(j, "prev_op", "");
            if (name.empty() || (prev_op != "start" && prev_op != "stop")) {
                return {false, false, "", "Invalid service rollback token", ""};
            }
            ActionRequest req;
            req.controller = "service";
            req.action = (prev_op == "start") ? "start_service" : "stop_service";
            req.target = name;
            req.origin = "user";
            return execute(req);
        } catch (...) {
            return {false, false, "", "Malformed service rollback token", ""};
        }
    }

private:
    std::shared_ptr<ControllerContext> ctx_;
};

} // namespace

std::vector<ServiceStatus> query_allowlisted_services(const SafetyAllowlist& allowlist) {
    std::vector<ServiceStatus> out;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    for (const auto& name : allowlist.services) {
        ServiceStatus ss{name, "UNKNOWN", true};
        if (scm) {
            SC_HANDLE svc = OpenServiceW(scm, win::utf8_to_wide(name).c_str(), SERVICE_QUERY_STATUS);
            if (svc) {
                SERVICE_STATUS st{};
                if (QueryServiceStatus(svc, &st)) {
                    ss.state = service_state_string(st.dwCurrentState);
                }
                CloseServiceHandle(svc);
            } else {
                ss.state = "NOT_FOUND";
            }
        }
        out.push_back(std::move(ss));
    }
    if (scm) CloseServiceHandle(scm);
    return out;
}

std::unique_ptr<IHwController> make_service_controller(std::shared_ptr<ControllerContext> ctx) {
    return std::make_unique<ServiceController>(std::move(ctx));
}

} // namespace cl
