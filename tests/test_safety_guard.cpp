#include <cstdlib>
#include <filesystem>
#include <iostream>

#define CL_CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL at line " << __LINE__ << ": " #expr "\n"; std::exit(1); } } while (0)

#include "common/config.hpp"
#include "common/win_utils.hpp"
#include "controllers/controller_registry.hpp"
#include "daemon/app_profiler.hpp"
#include "daemon/safety_guard.hpp"

namespace {

class DummyController final : public cl::IHwController {
public:
    explicit DummyController(std::string id_str) : id_(std::move(id_str)) {}
    std::string_view id() const override { return id_; }
    std::vector<cl::ActionSpec> supported_actions() const override { return {}; }
    cl::ActionResult execute(const cl::ActionRequest& req) override {
        executed_count++;
        last_target = req.target;
        return {true, false, "", "ok", nlohmann::json{{"controller", id_}, {"undo", req.target}}.dump()};
    }
    cl::ActionResult rollback(const std::string& token) override {
        rolled_back_count++;
        last_rollback = token;
        return {true, false, "", "rolled_back", ""};
    }

    int executed_count = 0;
    int rolled_back_count = 0;
    std::string last_target;
    std::string last_rollback;

private:
    std::string id_;
};

} // namespace

int main() {
    auto tmp_dir = std::filesystem::temp_directory_path() / "cl_test_safety";
    std::filesystem::remove_all(tmp_dir);
    std::filesystem::create_directories(tmp_dir);

    cl::AppProfiler profiler(tmp_dir / "profiles.json");
    cl::SafetyAllowlist allowlist;
    allowlist.services = {"MSSQLSERVER", "SQLWriter", "SQLTELEMETRY"};
    allowlist.anti_cheat_exact = {"vgc.exe", "EasyAntiCheat.exe"};
    allowlist.anti_cheat_prefixes = {"ACE-Guard"};

    std::vector<cl::ActionSpec> specs = {
        {"gpu", "set_gpu_pref", cl::SafetyTier::Tier2RequireApproval, ""},
        {"memory", "trim_process", cl::SafetyTier::Tier0Auto, ""},
        {"bg_apps", "set_bg_policy", cl::SafetyTier::Tier2RequireApproval, ""},
        {"bg_apps", "kill_process", cl::SafetyTier::Tier2RequireApproval, ""},
        {"service", "stop_service", cl::SafetyTier::Tier1AutoNotify, ""},
    };

    cl::SafetyGuard guard(tmp_dir / "audit.jsonl", allowlist, specs, &profiler);
    cl::ControllerRegistry reg;
    auto gpu_ctrl = std::make_unique<DummyController>("gpu");
    auto* gpu_raw = gpu_ctrl.get();
    reg.register_controller(std::move(gpu_ctrl));
    reg.register_controller(std::make_unique<DummyController>("memory"));
    reg.register_controller(std::make_unique<DummyController>("bg_apps"));
    reg.register_controller(std::make_unique<DummyController>("service"));

    // 1. Deny-list immutable checks
    CL_CHECK(cl::SafetyGuard::is_system_deny_listed("System"));
    CL_CHECK(cl::SafetyGuard::is_system_deny_listed("C:\\Windows\\System32\\csrss.exe"));
    CL_CHECK(cl::SafetyGuard::is_system_deny_listed("dwm.exe"));
    CL_CHECK(cl::SafetyGuard::is_system_deny_listed("explorer.exe"));
    CL_CHECK(cl::SafetyGuard::is_system_deny_listed("ControlLocal.exe"));
    CL_CHECK(cl::SafetyGuard::is_system_deny_listed("cl_daemon.exe"));
    CL_CHECK(cl::SafetyGuard::is_system_deny_listed("cl_elevated.exe"));
    CL_CHECK(!cl::SafetyGuard::is_system_deny_listed("notepad.exe"));

    // 2. Anti-cheat skip list checks (case-insensitive & prefix)
    CL_CHECK(guard.is_anti_cheat_listed("VGC.EXE"));
    CL_CHECK(guard.is_anti_cheat_listed("C:\\Riot\\vgtray.exe"));
    CL_CHECK(guard.is_anti_cheat_listed("EasyAntiCheat_EOS.exe"));
    CL_CHECK(guard.is_anti_cheat_listed("ACE-Guard Client.exe"));
    CL_CHECK(guard.is_anti_cheat_listed("SGuard64.exe"));
    CL_CHECK(guard.is_protected_process(1234, "C:\\Games\\Foo.exe", 1234, "", false));

    // 2b. Local AI process protection (non-kill actions protect AI servers)
    CL_CHECK(guard.is_protected_process(5555, "C:\\ai\\llama-server.exe", 0, "", false));
    CL_CHECK(guard.is_protected_process(5556, "C:\\ai\\litellm.exe", 0, "", false));
    CL_CHECK(cl::is_local_ai_process(5555, "C:\\ai\\llama-server.exe"));
    CL_CHECK(cl::is_local_ai_process(5556, "litellm.exe"));
    CL_CHECK(cl::is_local_ai_process(5557, "C:\\Ollama\\ollama.exe"));
    CL_CHECK(cl::is_local_ai_process(5559, "C:\\LMStudio\\llmster.exe"));
    CL_CHECK(cl::is_local_ai_process(5560, "C:\\Tools\\koboldcpp_cu12.exe"));
    CL_CHECK(cl::is_local_ai_process(5561, "C:\\Tools\\llama-cli.exe"));
    CL_CHECK(cl::is_local_ai_process(5562, "C:\\Tools\\tabbyapi.exe"));
    CL_CHECK(!cl::is_local_ai_process(5558, "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe"));

    // 3. user_pinned blocks non-user changes (case/slash invariant)
    profiler.pin_app("D:\\Games\\SampleGame\\Client-Win64-Shipping.exe", 2, "keep_alive", "game");
    cl::ActionRequest ai_gpu{"gpu", "set_gpu_pref", "d:/games/samplegame/client-win64-shipping.exe", {{"gpu_pref", 1}}, "spark_ai", "test"};
    auto res_pinned = guard.submit(ai_gpu, reg, cl::OperatingMode::Auto, 0, "");
    CL_CHECK(!res_pinned.ok);
    CL_CHECK(gpu_raw->executed_count == 0);

    // 4. Non-user GPU pref change for unpinned app queues Tier-2 proposal and deduplicates
    cl::ActionRequest ai_new{"gpu", "set_gpu_pref", "C:\\Apps\\NewApp.exe", {{"gpu_pref", 1}}, "spark_ai", "looks like browser"};
    auto r1 = guard.submit(ai_new, reg, cl::OperatingMode::Auto, 0, "");
    auto r2 = guard.submit(ai_new, reg, cl::OperatingMode::Auto, 0, "");
    CL_CHECK(r1.ok && r1.pending_approval);
    CL_CHECK(r1.proposal_id == r2.proposal_id);
    CL_CHECK(gpu_raw->executed_count == 0);

    // Approve proposal executes and emits rollback token
    auto ra = guard.approve_proposal(r1.proposal_id, reg, cl::OperatingMode::Auto, 0, "");
    CL_CHECK(ra.ok && !ra.rollback_token.empty());
    CL_CHECK(gpu_raw->executed_count == 1);

    // Rollback works
    auto rr = guard.rollback_action("", ra.rollback_token, reg);
    CL_CHECK(rr.ok && gpu_raw->rolled_back_count == 1);

    // 5. ManualPause blocks automated actions but allows user actions
    cl::ActionRequest auto_trim{"memory", "trim_process", "C:\\Apps\\Bg.exe", {{"pid", 9999}}, "rule", "auto trim"};
    auto rm = guard.submit(auto_trim, reg, cl::OperatingMode::ManualPause, 0, "");
    CL_CHECK(!rm.ok);
    auto ru = guard.submit({"memory", "trim_process", "C:\\Apps\\Bg.exe", {{"pid", 9999}}, "user", "manual"}, reg, cl::OperatingMode::ManualPause, 0, "");
    CL_CHECK(ru.ok);

    // 6. Disallowed service blocked
    auto rs_bad = guard.submit({"service", "stop_service", "WinDefend", {}, "user", "bad"}, reg, cl::OperatingMode::Auto, 0, "");
    CL_CHECK(!rs_bad.ok);
    auto rs_ok = guard.submit({"service", "stop_service", "MSSQLSERVER", {}, "user", "ok"}, reg, cl::OperatingMode::Auto, 0, "");
    CL_CHECK(rs_ok.ok);

    // 7. PID-only deny-list/self protection check (target empty, only params.pid set)
    uint32_t self_pid = 0;
    auto self_pids = cl::win::find_pids_by_name("test_safety_guard.exe");
    if (!self_pids.empty()) self_pid = self_pids[0];
    CL_CHECK(self_pid > 0);
    auto r_fg_pid = guard.submit({"memory", "trim_process", "", {{"pid", self_pid}}, "rule", "fg pid only"}, reg, cl::OperatingMode::Auto, self_pid, "");
    CL_CHECK(!r_fg_pid.ok);
    auto explorer_pids = cl::win::find_pids_by_name("explorer.exe");
    if (!explorer_pids.empty()) {
        auto r_exp = guard.submit({"bg_apps", "kill_process", "", {{"pid", explorer_pids[0]}}, "user", "must block explorer"}, reg, cl::OperatingMode::Auto, 0, "");
        CL_CHECK(!r_exp.ok);
        // Numeric PID string in req.target must ALSO resolve exe_path and block in evaluate_tier() / enqueue_proposal()
        std::string exp_pid_str = std::to_string(explorer_pids[0]);
        CL_CHECK(guard.evaluate_tier({"bg_apps", "kill_process", exp_pid_str, {}, "spark_ai", "numeric pid"}, cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);
        auto p_exp_num = guard.enqueue_proposal({"bg_apps", "kill_process", exp_pid_str, {}, "spark_ai", "numeric pid"}, "bad", "unknown", 0.9, cl::OperatingMode::Auto, 0, "");
        CL_CHECK(!p_exp_num.has_value());
    }
    // Numeric foreground PID string in req.target must block for non-user origin
    std::string self_pid_str = std::to_string(self_pid);
    CL_CHECK(guard.evaluate_tier({"memory", "trim_process", self_pid_str, nlohmann::json::object(), "rule", "numeric fg pid"}, cl::OperatingMode::Auto, self_pid, "") == cl::SafetyTier::Blocked);
    // Explicitly test null nlohmann::json params never throw
    CL_CHECK(guard.evaluate_tier({"memory", "trim_process", self_pid_str, nlohmann::json(nullptr), "rule", "null params"}, cl::OperatingMode::Auto, self_pid, "") == cl::SafetyTier::Blocked);
    CL_CHECK(guard.evaluate_tier({"service", "stop_service", "", nlohmann::json(nullptr), "user", "null svc params"}, cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);

    // 7b. Persisted rolled_back flag reconstructed across SafetyGuard reload
    {
        auto audit_file = tmp_dir / "audit.jsonl";
        cl::ActionRequest rb_req{"gpu", "set_gpu_pref", "C:\\Apps\\PersistRb.exe", {{"gpu_pref", 2}}, "user", "test persist rb"};
        auto r_exec = guard.submit(rb_req, reg, cl::OperatingMode::Auto, 0, "");
        CL_CHECK(r_exec.ok);
        std::string orig_id;
        for (const auto& a : guard.recent_audit(10)) {
            if (a.target == "C:\\Apps\\PersistRb.exe" && a.action == "set_gpu_pref") {
                orig_id = a.id;
                break;
            }
        }
        CL_CHECK(!orig_id.empty());
        auto r_rb = guard.rollback_action(orig_id, "", reg);
        CL_CHECK(r_rb.ok);

        cl::SafetyGuard reloaded(audit_file, allowlist, specs, &profiler);
        bool found_marked = false;
        for (const auto& a : reloaded.recent_audit(20)) {
            if (a.id == orig_id) {
                found_marked = a.rolled_back;
                break;
            }
        }
        CL_CHECK(found_marked);
    }

    // 8. enqueue_proposal blocks pinned set_bg_policy & non-allowlisted service
    auto p_pin_bg = guard.enqueue_proposal(
        {"bg_apps", "set_bg_policy", "D:\\Games\\SampleGame\\Client-Win64-Shipping.exe", {{"bg_policy", "pause_on_heavy"}}, "spark_ai", "bad"},
        "bad", "game", 0.9, cl::OperatingMode::Auto, 0, "");
    CL_CHECK(!p_pin_bg.has_value());
    auto p_bad_svc = guard.enqueue_proposal(
        {"service", "stop_service", "WinDefend", {}, "spark_ai", "bad"},
        "bad", "unknown", 0.9, cl::OperatingMode::Auto, 0, "");
    CL_CHECK(!p_bad_svc.has_value());

    // 9. Expired proposal emits auto-reject AuditEntry
    auto p_exp = guard.enqueue_proposal(
        {"gpu", "set_gpu_pref", "C:\\Apps\\ExpireMe.exe", {{"gpu_pref", 1}}, "spark_ai", "ttl test"},
        "ttl test", "browser", 0.8, cl::OperatingMode::Auto, 0, "");
    CL_CHECK(p_exp.has_value());
    size_t pruned = guard.prune_expired_proposals_at(p_exp->expires_ms + 1000);
    CL_CHECK(pruned == 1);
    auto audits = guard.recent_audit(10);
    bool found_exp_audit = false;
    for (const auto& a : audits) {
        if (a.message == "Expired after timeout" && a.target == "C:\\Apps\\ExpireMe.exe") {
            found_exp_audit = true;
            break;
        }
    }
    CL_CHECK(found_exp_audit);

    // 10. Real BackgroundAppsController: kill_process blocks system/anti-cheat & set_bg_policy rollback works
    auto bg_ctx = std::make_shared<cl::ControllerContext>();
    bg_ctx->root = tmp_dir;
    bg_ctx->is_protected_process = [&](uint32_t pid, const std::string& exe, bool fk) {
        return guard.is_protected_process(pid, exe, 0, "", fk);
    };
    bg_ctx->get_profile_bg_policy = [&](const std::string& exe) { return profiler.get_bg_policy(exe); };
    bg_ctx->set_profile_bg_policy = [&](const std::string& exe, const std::string& pol, const std::string& orig, std::string& err) {
        return profiler.set_bg_policy(exe, pol, orig, err);
    };
    auto real_bg = cl::make_background_apps_controller(bg_ctx);
    auto rk_sys = real_bg->execute({"bg_apps", "kill_process", "cl_daemon.exe", {{"pid", self_pid}}, "user", "test"});
    CL_CHECK(!rk_sys.ok);
    auto rk_ac = real_bg->execute({"bg_apps", "kill_process", "vgc.exe", {{"pid", self_pid}}, "user", "test"});
    CL_CHECK(!rk_ac.ok);
    std::string policy_exe = "C:\\Apps\\PolicyDemo.exe";
    std::string perr;
    CL_CHECK(profiler.set_bg_policy(policy_exe, "keep_alive", "user", perr));
    auto rpol = real_bg->execute({"bg_apps", "set_bg_policy", policy_exe, {{"bg_policy", "pause_on_heavy"}}, "user", "change"});
    CL_CHECK(rpol.ok && !rpol.rollback_token.empty());
    CL_CHECK(profiler.get_bg_policy(policy_exe) == "pause_on_heavy");
    auto rpol_rb = real_bg->rollback(rpol.rollback_token);
    CL_CHECK(rpol_rb.ok);
    CL_CHECK(profiler.get_bg_policy(policy_exe) == "keep_alive");

    // 10b. Non-user kill_process on Local AI and user_pinned apps must be Blocked (not Tier-2)
    CL_CHECK(guard.evaluate_tier(
        {"bg_apps", "kill_process", "C:\\ai\\llama-server.exe", {}, "rule", "auto kill ai"},
        cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);
    CL_CHECK(guard.evaluate_tier(
        {"bg_apps", "kill_process", "C:\\ai\\llama-server.exe", {}, "spark_ai", "ai kill ai"},
        cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);
    CL_CHECK(!guard.enqueue_proposal(
        {"bg_apps", "kill_process", "C:\\ai\\llama-server.exe", {}, "spark_ai", "ai kill ai"},
        "bad", "unknown", 0.9, cl::OperatingMode::Auto, 0, "").has_value());

    CL_CHECK(guard.evaluate_tier(
        {"bg_apps", "kill_process", "D:\\Games\\SampleGame\\Client-Win64-Shipping.exe", {}, "rule", "auto kill pinned"},
        cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);
    CL_CHECK(!guard.enqueue_proposal(
        {"bg_apps", "kill_process", "D:\\Games\\SampleGame\\Client-Win64-Shipping.exe", {}, "spark_ai", "ai kill pinned"},
        "bad", "game", 0.9, cl::OperatingMode::Auto, 0, "").has_value());

    // 10c. Strict PID parsing rejects non-numeric/empty strings and accepts valid digits
    uint32_t parsed_pid = 0;
    CL_CHECK(!cl::win::parse_strict_pid("", parsed_pid));
    CL_CHECK(!cl::win::parse_strict_pid("123abc", parsed_pid));
    CL_CHECK(!cl::win::parse_strict_pid("-1", parsed_pid));
    CL_CHECK(!cl::win::parse_strict_pid("0", parsed_pid));
    CL_CHECK(cl::win::parse_strict_pid("12345", parsed_pid));
    CL_CHECK(parsed_pid == 12345);

    // 10d. Malformed non-.exe kill_process target must be Blocked (not queued as Tier-2)
    CL_CHECK(guard.evaluate_tier(
        {"bg_apps", "kill_process", "123abc", {}, "user", "malformed pid"},
        cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);
    CL_CHECK(guard.evaluate_tier(
        {"bg_apps", "kill_process", "123abc", {}, "rule", "malformed pid"},
        cl::OperatingMode::Auto, 0, "") == cl::SafetyTier::Blocked);

    std::filesystem::remove_all(tmp_dir);
    std::cout << "test_safety_guard: PASS\n";
    return 0;
}
