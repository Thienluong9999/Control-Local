#include "common/app_modes.hpp"
#include "common/ipc.hpp"
#include "common/types.hpp"
#include "common/win_utils.hpp"

#include <shellapi.h>

#include <algorithm>
#include <cstdlib>
#include <string>

namespace cl {

namespace {

void write_cli_line(const std::string& line) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    bool attached = false;
    if (!h || h == INVALID_HANDLE_VALUE || GetFileType(h) == FILE_TYPE_UNKNOWN) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            attached = true;
            h = GetStdHandle(STD_OUTPUT_HANDLE);
        }
    }
    if (h && h != INVALID_HANDLE_VALUE) {
        std::string out = line + "\n";
        DWORD written = 0;
        WriteFile(h, out.data(), static_cast<DWORD>(out.size()), &written, nullptr);
    }
    if (attached) {
        FreeConsole();
    }
}

bool parse_double_arg(const std::string& s, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    if (!end || *end != '\0' || !(v == v)) return false;
    out = v;
    return true;
}

} // namespace

int run_prep_ai_main(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    nlohmann::json payload = nlohmann::json::object();
    payload["allow_purge_standby"] = true;
    payload["reason"] = "CLI --prep-ai";
    uint32_t timeout_ms = 15000;
    std::string parse_err;

    auto read_opt = [&](int& i, const std::string& raw, const std::string& low, const std::string& key, std::string& val) -> bool {
        if (low == key) {
            if (i + 1 >= argc) {
                parse_err = "Missing value for " + key;
                return false;
            }
            val = win::wide_to_utf8(argv[++i]);
            return true;
        }
        if (low.size() > key.size() + 1 && low.rfind(key + "=", 0) == 0) {
            val = raw.substr(key.size() + 1);
            return true;
        }
        return false;
    };

    if (argv) {
        for (int i = 1; i < argc && parse_err.empty(); ++i) {
            std::string raw = win::wide_to_utf8(argv[i]);
            std::string low = win::to_lower_ascii(raw);
            std::string val;

            if (low == "--prep-ai") continue;
            if (low == "--no-standby") {
                payload["allow_purge_standby"] = false;
                continue;
            }
            if (low == "--trim-pinned") {
                payload["trim_pinned"] = true;
                continue;
            }
            if (low == "--help" || low == "-h") {
                write_cli_line("{\"ok\":true,\"usage\":\"ControlLocal.exe --prep-ai [--need-ram-gb N] [--model-path PATH] [--mode ai_coding|auto] [--power high_perf|balanced] [--min-mb N] [--no-standby] [--timeout-ms N]\"}");
                LocalFree(argv);
                return 0;
            }
            if (read_opt(i, raw, low, "--need-ram-gb", val)) {
                double gb = 0.0;
                if (!parse_double_arg(val, gb) || gb < 0.0 || gb > 1024.0) {
                    parse_err = "Invalid --need-ram-gb value";
                } else {
                    payload["required_ram_gb"] = gb;
                }
                continue;
            }
            if (read_opt(i, raw, low, "--model-path", val)) {
                payload["model_path"] = val;
                continue;
            }
            if (read_opt(i, raw, low, "--mode", val)) {
                std::string m = win::to_lower_ascii(val);
                if (m != "auto" && m != "gaming" && m != "ai_coding" && m != "eco" && m != "manual_pause") {
                    parse_err = "Invalid --mode value (expected auto|gaming|ai_coding|eco|manual_pause)";
                } else {
                    payload["set_mode"] = m;
                }
                continue;
            }
            if (read_opt(i, raw, low, "--power", val)) {
                std::string p = win::to_lower_ascii(val);
                if (p != "high_perf" && p != "balanced" && p != "power_saver") {
                    parse_err = "Invalid --power value (expected high_perf|balanced|power_saver)";
                } else {
                    payload["set_power_plan"] = p;
                }
                continue;
            }
            if (read_opt(i, raw, low, "--min-mb", val)) {
                double mb = 0.0;
                if (!parse_double_arg(val, mb) || mb < 10.0 || mb > 2048.0) {
                    parse_err = "Invalid --min-mb value";
                } else {
                    payload["min_mb"] = mb;
                }
                continue;
            }
            if (read_opt(i, raw, low, "--timeout-ms", val)) {
                double ms = 0.0;
                if (!parse_double_arg(val, ms)) {
                    parse_err = "Invalid --timeout-ms value";
                } else {
                    timeout_ms = static_cast<uint32_t>(std::clamp(ms, 500.0, 60000.0));
                }
                continue;
            }
            parse_err = "Unknown argument: " + raw;
        }
        LocalFree(argv);
    }

    if (!parse_err.empty()) {
        write_cli_line(nlohmann::json{{"ok", false}, {"error", parse_err}}.dump());
        return 1;
    }

    // Fast reachability probe (1.5s) before potentially longer prepare_for_ai call
    ipc::IpcClient client;
    nlohmann::json ping = client.send_request("ping", nlohmann::json::object(), 1500);
    if (!ping.value("ok", false)) {
        write_cli_line(nlohmann::json{
            {"ok", false},
            {"daemon_online", false},
            {"error", ping.value("error", "ControlLocal daemon is not running")}
        }.dump());
        return 2;
    }

    nlohmann::json resp = client.send_request("prepare_for_ai", payload, timeout_ms);
    if (resp.value("ok", false) && resp.contains("data") && resp["data"].is_object()) {
        nlohmann::json out = resp["data"];
        out["daemon_online"] = true;
        write_cli_line(out.dump());
        return out.value("ok", true) ? 0 : 1;
    }

    write_cli_line(nlohmann::json{
        {"ok", false},
        {"daemon_online", true},
        {"error", resp.value("error", "prepare_for_ai failed")}
    }.dump());
    return 1;
}

} // namespace cl
