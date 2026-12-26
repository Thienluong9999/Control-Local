#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

namespace cl::ipc {

inline constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\ControlLocalIPC";
inline constexpr uint32_t kMinFrameBytes = 1;
inline constexpr uint32_t kMaxFrameBytes = 524288;

using CommandHandler = std::function<nlohmann::json(const std::string& cmd, const nlohmann::json& payload)>;

class IpcServer {
public:
    IpcServer() = default;
    ~IpcServer();

    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    bool start(CommandHandler handler, const wchar_t* pipe_name = kPipeName);
    void stop();
    bool is_running() const { return running_.load(); }
    int64_t last_client_activity_ms() const { return last_client_ms_.load(); }

private:
    void accept_loop();
    void handle_client(void* pipe_handle);

    void* stop_event_ = nullptr;
    std::wstring pipe_name_;
    CommandHandler handler_;
    std::atomic<bool> running_{false};
    std::atomic<int64_t> last_client_ms_{0};
    std::thread accept_thread_;
    std::mutex clients_mtx_;
    std::condition_variable clients_cv_;
    size_t active_clients_ = 0;
};

class IpcClient {
public:
    explicit IpcClient(std::wstring pipe_name = kPipeName);
    ~IpcClient();

    IpcClient(const IpcClient&) = delete;
    IpcClient& operator=(const IpcClient&) = delete;

    // Returns {"ok": bool, "error": string, "data": json}
    nlohmann::json send_request(const std::string& cmd,
                                const nlohmann::json& payload = nlohmann::json::object(),
                                uint32_t timeout_ms = 2000);

private:
    bool connect_locked(uint32_t timeout_ms, std::string& out_error);
    void disconnect_locked();

    std::wstring pipe_name_;
    void* pipe_handle_ = nullptr;
    std::mutex mtx_;
};

bool encode_frame(const nlohmann::json& j, std::vector<uint8_t>& out_buf);
bool decode_frame(const uint8_t* data, size_t size, nlohmann::json& out_json);

} // namespace cl::ipc
