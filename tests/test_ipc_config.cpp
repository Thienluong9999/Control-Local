#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>

#define CL_CHECK(expr) do { if (!(expr)) { std::cerr << "FAIL at line " << __LINE__ << ": " #expr "\n"; std::exit(1); } } while (0)

#include "common/config.hpp"
#include "common/ipc.hpp"
#include "common/types.hpp"
#include "common/win_utils.hpp"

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
    CL_CHECK(cfg.rules.ram_warn_gb == 15.5);
    CL_CHECK(!cfg.allowlist.is_service_allowed("MSSQLSERVER"));
    CL_CHECK(!cfg.allowlist.is_service_allowed("WinDefend"));
    CL_CHECK(!cfg.actions.empty());
    CL_CHECK(!cfg.ai_rules_md.empty());
    CL_CHECK(!cfg.tool_grammar_gbnf.empty());
    CL_CHECK(!cfg.ai_profiles.profiles.empty() || !cfg.ai_profiles.extensions.empty());

    // 3. Live Named Pipe IPC round-trip on test pipe name
    const wchar_t* test_pipe = L"\\\\.\\pipe\\ControlLocalIPC_UnitTest";
    cl::ipc::IpcServer server;
    CL_CHECK(server.start([](const std::string& cmd, const nlohmann::json& payload) {
        return nlohmann::json{{"ok", true}, {"error", ""}, {"data", {{"echo_cmd", cmd}, {"echo", payload}}}};
    }, test_pipe));

    cl::ipc::IpcClient client(test_pipe);
    auto resp = client.send_request("ping", {{"val", 42}}, 2000);
    CL_CHECK(resp["ok"] == true);
    CL_CHECK(resp["data"]["echo_cmd"] == "ping");
    CL_CHECK(resp["data"]["echo"]["val"] == 42);
    server.stop();

    // 4. Canonical path normalization
    CL_CHECK(cl::win::canonical_path("\"D:/Games//Wuthering/Game.EXE\" ") == "d:\\games\\wuthering\\game.exe");

    std::cout << "test_ipc_config: PASS\n";
    return 0;
}
