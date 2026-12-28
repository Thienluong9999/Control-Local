#include "daemon/ai_bridge.hpp"
#include "controllers/controller_registry.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#pragma comment(lib, "ws2_32.lib")

#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

namespace cl {

namespace {

struct JobGuard {
    HANDLE job = nullptr;
    HANDLE proc = nullptr;
    HANDLE thread = nullptr;
    bool registered_classifier_pid = false;
    void track_classifier_pid(uint32_t pid) {
        register_internal_classifier_pid(pid);
        registered_classifier_pid = (pid != 0);
    }
    ~JobGuard() {
        if (proc) {
            TerminateProcess(proc, 0);
            WaitForSingleObject(proc, 1000);
            CloseHandle(proc);
        }
        if (thread) CloseHandle(thread);
        if (job) CloseHandle(job); // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE guarantees 100% cleanup
        if (registered_classifier_pid) {
            register_internal_classifier_pid(0);
        }
    }
};

std::string http_request(int port, const wchar_t* method, const wchar_t* path, const std::string& body, DWORD timeout_ms) {
    HINTERNET session = WinHttpOpen(L"ControlLocal/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0);
    if (!session) return {};
    WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
    HINTERNET connect = WinHttpConnect(session, L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0);
    std::string response;
    if (connect) {
        HINTERNET req = WinHttpOpenRequest(connect, method, path, nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (req) {
            const wchar_t* hdrs = body.empty() ? nullptr : L"Content-Type: application/json\r\n";
            BOOL ok = WinHttpSendRequest(req, hdrs, hdrs ? static_cast<DWORD>(-1L) : 0,
                                         body.empty() ? nullptr : const_cast<char*>(body.data()),
                                         static_cast<DWORD>(body.size()),
                                         static_cast<DWORD>(body.size()), 0);
            if (ok && WinHttpReceiveResponse(req, nullptr)) {
                DWORD status = 0, sz = sizeof(status);
                WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    nullptr, &status, &sz, nullptr);
                if (status >= 200 && status < 300) {
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(req, &avail) && avail > 0) {
                        std::string chunk(avail, '\0');
                        DWORD got = 0;
                        if (!WinHttpReadData(req, chunk.data(), avail, &got) || got == 0) break;
                        chunk.resize(got);
                        response += chunk;
                    }
                }
            }
            WinHttpCloseHandle(req);
        }
        WinHttpCloseHandle(connect);
    }
    WinHttpCloseHandle(session);
    return response;
}

bool is_local_port_available(int port) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return true;
    bool available = true;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u_short>(port));
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
            const int err = WSAGetLastError();
            if (err == WSAEADDRINUSE || err == WSAEACCES) {
                available = false;
            }
        }
        closesocket(s);
    }
    WSACleanup();
    return available;
}

bool preflight_classifier(const TelemetrySnapshot* snap, int port, std::string& out_error) {
    if (is_local_ai_running(nullptr) || (snap && snap->nvml_available && snap->rtx_vram_free_mb < 1500.0)) {
        out_error = "Skipped classifier: Local AI active or insufficient free VRAM";
        return false;
    }
    if (!is_local_port_available(port)) {
        out_error = "Classifier port " + std::to_string(port) + " already in use";
        return false;
    }
    return true;
}

bool wait_server_ready(int port, HANDLE proc_handle, int max_wait_ms = 25000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_wait_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (proc_handle && WaitForSingleObject(proc_handle, 0) != WAIT_TIMEOUT) {
            return false;
        }
        std::string r = http_request(port, L"GET", L"/health", "", 1000);
        if (!r.empty()) {
            try {
                auto j = nlohmann::json::parse(r);
                if (j.is_object() && j.value("status", "") == "ok") return true;
            } catch (...) {}
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }
    return false;
}

bool target_allowed_in_snapshot(const std::string& target, const TelemetrySnapshot& snap, const std::string& explicit_target) {
    if (target.empty()) return false;
    std::string tc = win::canonical_path(target);
    if (!explicit_target.empty() && tc == win::canonical_path(explicit_target)) return true;
    if (!snap.fg_exe_path.empty() && tc == win::canonical_path(snap.fg_exe_path)) return true;
    if (!snap.fg_name.empty() && win::to_lower_ascii(target) == win::to_lower_ascii(snap.fg_name)) return true;
    return false;
}

} // namespace

AiBridge::AiBridge(std::filesystem::path root, SafetyGuard* safety, AppProfiler* profiler)
    : root_(std::move(root)), safety_(safety), profiler_(profiler) {}

bool AiBridge::classify_unknown_app(const TelemetrySnapshot& snap,
                                    const std::string& target_exe_path,
                                    const AiProfilesConfig& ai_cfg,
                                    const std::string& ai_rules_md,
                                    const std::string& tool_grammar_gbnf,
                                    std::string& out_message) {
    if (!ai_cfg.classifier.enabled) {
        out_message = "On-demand AI classifier is disabled in AI Settings";
        return false;
    }

    const std::string llama_utf8 = trim_ascii_ws(ai_cfg.llama_server_exe);
    const std::string model_utf8 = trim_ascii_ws(ai_cfg.classifier.model_path);
    std::wstring llama_exe = win::utf8_to_wide(llama_utf8);
    std::wstring model_path = win::utf8_to_wide(model_utf8);
    std::error_code ec_exe, ec_mod;
    if (llama_utf8.empty() || model_utf8.empty() ||
        !std::filesystem::is_regular_file(llama_exe, ec_exe) || ec_exe ||
        !std::filesystem::is_regular_file(model_path, ec_mod) || ec_mod) {
        out_message = "Classifier model or llama-server.exe not configured (set a compact tool-calling GGUF in Tab 3 -> GPU & Local AI -> Cài đặt AI)";
        return false;
    }

    bool expected = false;
    if (!busy_.compare_exchange_strong(expected, true)) {
        out_message = "AI classifier is already running";
        return false;
    }
    struct BusyReset {
        std::atomic<bool>& flag;
        ~BusyReset() { flag.store(false); }
    } reset{busy_};

    int port = (ai_cfg.classifier.port >= 1024 && ai_cfg.classifier.port <= 65535) ? ai_cfg.classifier.port : 8089;
    if (!preflight_classifier(&snap, port, out_message)) {
        return false;
    }

    JobGuard guard;
    guard.job = CreateJobObjectW(nullptr, nullptr);
    if (guard.job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(guard.job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    std::wstring cmd = L"\"" + llama_exe + L"\" -m \"" + model_path +
                       L"\" --host 127.0.0.1 --port " + std::to_wstring(port);
    std::string flat_extra = flatten_args_whitespace(ai_cfg.classifier.extra_args);
    if (!flat_extra.empty()) {
        cmd += L" " + win::utf8_to_wide(flat_extra);
    }

    std::wstring work_dir = std::filesystem::path(llama_exe).parent_path().wstring();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                        work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi)) {
        out_message = "Failed to spawn on-demand AI classifier";
        return false;
    }
    guard.proc = pi.hProcess;
    guard.thread = pi.hThread;
    guard.track_classifier_pid(pi.dwProcessId);
    if (!guard.job || !AssignProcessToJobObject(guard.job, guard.proc) ||
        ResumeThread(guard.thread) == static_cast<DWORD>(-1)) {
        out_message = "Failed to initialize on-demand AI classifier process";
        return false;
    }

    if (!wait_server_ready(port, guard.proc, 25000)) {
        out_message = (WaitForSingleObject(guard.proc, 0) != WAIT_TIMEOUT)
                          ? ("On-demand AI classifier exited unexpectedly on port " + std::to_string(port))
                          : ("On-demand AI classifier timed out starting on port " + std::to_string(port));
        return false;
    }

    nlohmann::json user_ctx = {
        {"target_exe_path", target_exe_path},
        {"snapshot", snap}
    };
    std::string prompt = ai_rules_md + "\n\nSnapshot JSON:\n" + user_ctx.dump() + "\n\nJSON response:";
    nlohmann::json req_body = {
        {"prompt", prompt},
        {"n_predict", 512},
        {"temperature", 0.1},
        {"stop", nlohmann::json::array({"```", "\n\n\n"})}
    };
    if (!tool_grammar_gbnf.empty()) {
        req_body["grammar"] = tool_grammar_gbnf;
    }

    std::string raw_resp = http_request(port, L"POST", L"/completion", req_body.dump(), 30000);
    if (raw_resp.empty()) {
        out_message = "Empty response from on-demand AI classifier";
        return false;
    }

    try {
        auto outer = nlohmann::json::parse(raw_resp);
        std::string content = json_param(outer, "content", "");
        auto parsed = nlohmann::json::parse(content);

        std::string reasoning = json_param(parsed, "reasoning_short", "");
        std::string category = json_param(parsed, "app_category", "unknown");
        double confidence = json_param(parsed, "confidence", 0.5);

        int queued = 0;
        if (auto it = parsed.find("recommended_actions"); it != parsed.end() && it->is_array()) {
            for (const auto& aj : *it) {
                if (!aj.is_object()) continue;
                ActionRequest areq;
                areq.controller = json_param(aj, "controller", "");
                areq.action = json_param(aj, "action", "");
                areq.target = json_param(aj, "target", "");
                if (auto pit = aj.find("params"); pit != aj.end() && pit->is_object()) {
                    areq.params = *pit;
                }
                areq.origin = "spark_ai";
                areq.reason = json_param(aj, "reason", reasoning);

                if (!target_allowed_in_snapshot(areq.target, snap, target_exe_path)) {
                    continue;
                }
                if (safety_ && safety_->enqueue_proposal(areq, reasoning, category, confidence,
                                                         OperatingMode::Auto, snap.fg_pid, snap.fg_exe_path)) {
                    ++queued;
                }
            }
        }

        out_message = "AI classified " + win::basename_lower(target_exe_path) +
                      " as '" + category + "' (queued " + std::to_string(queued) + " Tier-2 proposal(s))";
        if (queued == 0 && !target_exe_path.empty() && profiler_ && !profiler_->is_user_pinned(target_exe_path)) {
            std::string err;
            profiler_->set_category(target_exe_path, category, "spark_ai", err);
        }
        return true;
    } catch (const std::exception& e) {
        out_message = std::string("Failed to parse AI JSON: ") + e.what();
        return false;
    }
}

bool AiBridge::analyze_storage_candidates(const std::vector<StorageCandidate>& candidates,
                                          const AiProfilesConfig& ai_cfg,
                                          const std::string& storage_ai_rules_md,
                                          const std::string& storage_grammar_gbnf,
                                          std::vector<StorageAiAdvice>& out_advice,
                                          std::string& out_message,
                                          const TelemetrySnapshot* snap) {
    out_advice.clear();
    if (!ai_cfg.classifier.enabled) {
        out_message = "On-demand AI classifier is disabled in AI Settings";
        return false;
    }

    // Pick at most 8 largest ambiguous/review candidates using short numeric IDs ("1".."8")
    // so compact 3B-8B models never misspell long hex IDs and stay well within token budget.
    nlohmann::json compact_items = nlohmann::json::array();
    std::vector<std::string> idx_to_real_id;
    for (const auto& c : candidates) {
        if (compact_items.size() >= 8) break;
        if (c.risk == "safe" && c.category == "temp_cache") continue;
        std::string short_id = std::to_string(idx_to_real_id.size() + 1);
        idx_to_real_id.push_back(c.id);
        compact_items.push_back({
            {"id", short_id},
            {"path", c.path},
            {"category", c.category},
            {"size_mb", static_cast<int>(c.size_bytes / (1024 * 1024))},
            {"file_count", c.file_count},
            {"age_days", c.age_days},
            {"is_dir", c.is_dir},
            {"ext", c.top_extensions}
        });
    }
    if (compact_items.empty()) {
        out_message = "No ambiguous/review candidates to analyze";
        return true;
    }

    const std::string llama_utf8 = trim_ascii_ws(ai_cfg.llama_server_exe);
    const std::string model_utf8 = trim_ascii_ws(ai_cfg.classifier.model_path);
    std::wstring llama_exe = win::utf8_to_wide(llama_utf8);
    std::wstring model_path = win::utf8_to_wide(model_utf8);
    std::error_code ec_exe, ec_mod;
    if (llama_utf8.empty() || model_utf8.empty() ||
        !std::filesystem::is_regular_file(llama_exe, ec_exe) || ec_exe ||
        !std::filesystem::is_regular_file(model_path, ec_mod) || ec_mod) {
        out_message = "Classifier model or llama-server.exe not configured (set a compact tool-calling GGUF in Tab 3 -> GPU & Local AI -> Cài đặt AI)";
        return false;
    }

    bool expected = false;
    if (!busy_.compare_exchange_strong(expected, true)) {
        out_message = "AI classifier is already running";
        return false;
    }
    struct BusyReset {
        std::atomic<bool>& flag;
        ~BusyReset() { flag.store(false); }
    } reset{busy_};

    int port = (ai_cfg.classifier.port >= 1024 && ai_cfg.classifier.port <= 65535) ? ai_cfg.classifier.port : 8089;
    if (!preflight_classifier(snap, port, out_message)) {
        return false;
    }

    JobGuard guard;
    guard.job = CreateJobObjectW(nullptr, nullptr);
    if (guard.job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(guard.job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    std::wstring cmd = L"\"" + llama_exe + L"\" -m \"" + model_path +
                       L"\" --host 127.0.0.1 --port " + std::to_wstring(port);
    std::string flat_extra = flatten_args_whitespace(ai_cfg.classifier.extra_args);
    if (!flat_extra.empty()) {
        cmd += L" " + win::utf8_to_wide(flat_extra);
    }

    std::wstring work_dir = std::filesystem::path(llama_exe).parent_path().wstring();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                        work_dir.empty() ? nullptr : work_dir.c_str(), &si, &pi)) {
        out_message = "Failed to spawn on-demand AI storage advisor";
        return false;
    }
    guard.proc = pi.hProcess;
    guard.thread = pi.hThread;
    guard.track_classifier_pid(pi.dwProcessId);
    if (!guard.job || !AssignProcessToJobObject(guard.job, guard.proc) ||
        ResumeThread(guard.thread) == static_cast<DWORD>(-1)) {
        out_message = "Failed to initialize on-demand AI storage advisor process";
        return false;
    }

    if (!wait_server_ready(port, guard.proc, 25000)) {
        out_message = (WaitForSingleObject(guard.proc, 0) != WAIT_TIMEOUT)
                          ? ("On-demand AI advisor exited unexpectedly on port " + std::to_string(port))
                          : ("On-demand AI advisor timed out starting on port " + std::to_string(port));
        return false;
    }

    std::string prompt = storage_ai_rules_md + "\n\nCandidates JSON:\n" +
                         compact_items.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) +
                         "\n\nJSON response:";
    nlohmann::json req_body = {
        {"prompt", prompt},
        {"n_predict", 1024},
        {"temperature", 0.1},
        {"stop", nlohmann::json::array({"```", "\n\n\n"})}
    };
    if (!storage_grammar_gbnf.empty()) {
        req_body["grammar"] = storage_grammar_gbnf;
    }

    std::string raw_resp = http_request(port, L"POST", L"/completion",
                                        req_body.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace),
                                        45000);
    if (raw_resp.empty()) {
        out_message = "Empty response from on-demand AI storage advisor";
        return false;
    }

    try {
        auto outer = nlohmann::json::parse(raw_resp);
        std::string content = json_param(outer, "content", "");
        auto parsed = nlohmann::json::parse(content);
        if (auto it = parsed.find("items"); it != parsed.end() && it->is_array()) {
            for (const auto& ij : *it) {
                if (!ij.is_object()) continue;
                StorageAiAdvice a;
                std::string raw_id = json_param(ij, "id", "");
                // Map short numeric ID ("1".."8") back to the real candidate ID
                try {
                    size_t idx = std::stoul(raw_id);
                    if (idx >= 1 && idx <= idx_to_real_id.size()) {
                        a.id = idx_to_real_id[idx - 1];
                    } else {
                        a.id = raw_id;
                    }
                } catch (...) {
                    a.id = raw_id;
                }
                a.risk = json_param(ij, "risk", "review");
                a.reason_short = json_param(ij, "reason_short", "");
                a.confidence = json_param(ij, "confidence", 0.5);
                if (!a.id.empty()) out_advice.push_back(std::move(a));
            }
        }
        out_message = "AI analyzed " + std::to_string(out_advice.size()) + " item(s) and released VRAM";
        return true;
    } catch (const std::exception& e) {
        out_message = std::string("Failed to parse AI storage JSON: ") + e.what();
        return false;
    }
}

} // namespace cl
