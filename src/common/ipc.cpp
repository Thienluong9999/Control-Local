#include "common/ipc.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>

namespace cl::ipc {

namespace {

bool write_exact(HANDLE h, const void* buf, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - sent, 65536));
        DWORD written = 0;
        if (!WriteFile(h, p + sent, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        sent += written;
    }
    return true;
}

bool read_exact(HANDLE h, void* buf, size_t len) {
    uint8_t* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    while (got < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - got, 65536));
        DWORD read_n = 0;
        if (!ReadFile(h, p + got, chunk, &read_n, nullptr) || read_n == 0) {
            return false;
        }
        got += read_n;
    }
    return true;
}

bool read_message(HANDLE h, nlohmann::json& out) {
    uint32_t len = 0;
    if (!read_exact(h, &len, sizeof(len))) return false;
    if (len < kMinFrameBytes || len > kMaxFrameBytes) return false;
    std::string payload(len, '\0');
    if (!read_exact(h, payload.data(), len)) return false;
    try {
        out = nlohmann::json::parse(payload);
        return true;
    } catch (...) {
        return false;
    }
}

bool write_message(HANDLE h, const nlohmann::json& j) {
    std::vector<uint8_t> frame;
    if (!encode_frame(j, frame)) return false;
    return write_exact(h, frame.data(), frame.size());
}

} // namespace

bool encode_frame(const nlohmann::json& j, std::vector<uint8_t>& out_buf) {
    std::string text;
    try {
        text = j.dump();
    } catch (...) {
        return false;
    }
    if (text.size() < kMinFrameBytes || text.size() > kMaxFrameBytes) {
        return false;
    }
    uint32_t len = static_cast<uint32_t>(text.size());
    out_buf.resize(sizeof(len) + text.size());
    std::memcpy(out_buf.data(), &len, sizeof(len));
    std::memcpy(out_buf.data() + sizeof(len), text.data(), text.size());
    return true;
}

bool decode_frame(const uint8_t* data, size_t size, nlohmann::json& out_json) {
    if (!data || size < sizeof(uint32_t)) return false;
    uint32_t len = 0;
    std::memcpy(&len, data, sizeof(len));
    if (len < kMinFrameBytes || len > kMaxFrameBytes) return false;
    if (size != sizeof(uint32_t) + len) return false;
    try {
        out_json = nlohmann::json::parse(reinterpret_cast<const char*>(data + sizeof(uint32_t)),
                                         reinterpret_cast<const char*>(data + sizeof(uint32_t) + len));
        return true;
    } catch (...) {
        return false;
    }
}

IpcServer::~IpcServer() {
    stop();
}

bool IpcServer::start(CommandHandler handler, const wchar_t* pipe_name) {
    if (running_.load()) return false;
    handler_ = std::move(handler);
    pipe_name_ = pipe_name ? pipe_name : kPipeName;
    HANDLE first_pipe = CreateNamedPipeW(
        pipe_name_.c_str(),
        PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        65536,
        65536,
        1000,
        nullptr);
    if (first_pipe == INVALID_HANDLE_VALUE) {
        return false;
    }
    running_.store(true);
    accept_thread_ = std::thread([this, first_pipe]() {
        HANDLE pipe = first_pipe;
        while (running_.load()) {
            if (pipe == INVALID_HANDLE_VALUE) {
                pipe = CreateNamedPipeW(
                    pipe_name_.c_str(),
                    PIPE_ACCESS_DUPLEX,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                    PIPE_UNLIMITED_INSTANCES,
                    65536,
                    65536,
                    1000,
                    nullptr);
                if (pipe == INVALID_HANDLE_VALUE) {
                    Sleep(100);
                    continue;
                }
            }
            BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
            if (!running_.load()) {
                CloseHandle(pipe);
                break;
            }
            if (connected) {
                HANDLE client_pipe = pipe;
                pipe = INVALID_HANDLE_VALUE;
                {
                    std::lock_guard<std::mutex> lk(clients_mtx_);
                    ++active_clients_;
                }
                std::thread([this, client_pipe]() {
                    handle_client(client_pipe);
                    std::lock_guard<std::mutex> lk(clients_mtx_);
                    if (active_clients_ > 0) --active_clients_;
                    if (active_clients_ == 0) clients_cv_.notify_all();
                }).detach();
            } else {
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
            }
        }
        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
        }
    });
    return true;
}

void IpcServer::stop() {
    if (!running_.exchange(false)) return;
    // Unblock ConnectNamedPipe by briefly connecting a dummy handle
    HANDLE dummy = CreateFileW(pipe_name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (dummy != INVALID_HANDLE_VALUE) {
        CloseHandle(dummy);
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    std::unique_lock<std::mutex> lk(clients_mtx_);
    clients_cv_.wait(lk, [this]() { return active_clients_ == 0; });
}

void IpcServer::accept_loop() {}

void IpcServer::handle_client(void* pipe_handle) {
    HANDLE pipe = static_cast<HANDLE>(pipe_handle);
    nlohmann::json req;
    if (read_message(pipe, req)) {
        last_client_ms_.store(win::now_epoch_ms());
        std::string cmd = (req.is_object() && req.contains("cmd") && req["cmd"].is_string())
                              ? req["cmd"].get<std::string>()
                              : std::string();
        nlohmann::json payload = req.contains("payload") && !req["payload"].is_null()
                                     ? req["payload"]
                                     : nlohmann::json::object();
        nlohmann::json resp;
        try {
            if (handler_) {
                resp = handler_(cmd, payload);
            } else {
                resp = {{"ok", false}, {"error", "No IPC handler"}, {"data", nullptr}};
            }
        } catch (const std::exception& e) {
            resp = {{"ok", false}, {"error", e.what()}, {"data", nullptr}};
        } catch (...) {
            resp = {{"ok", false}, {"error", "Unhandled IPC exception"}, {"data", nullptr}};
        }
        write_message(pipe, resp);
        FlushFileBuffers(pipe);
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
}

IpcClient::IpcClient(std::wstring pipe_name) : pipe_name_(std::move(pipe_name)) {}

nlohmann::json IpcClient::send_request(const std::string& cmd,
                                       const nlohmann::json& payload,
                                       uint32_t timeout_ms) {
    auto fail = [](const std::string& msg) {
        return nlohmann::json{{"ok", false}, {"error", msg}, {"data", nlohmann::json::object()}};
    };

    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD start = GetTickCount();
    while (true) {
        pipe = CreateFileW(pipe_name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) break;
        DWORD err = GetLastError();
        if (err != ERROR_PIPE_BUSY) {
            return fail("Daemon IPC pipe unavailable (err=" + std::to_string(err) + ")");
        }
        DWORD elapsed = GetTickCount() - start;
        if (elapsed >= timeout_ms) {
            return fail("Daemon IPC pipe busy timeout");
        }
        WaitNamedPipeW(pipe_name_.c_str(), std::min<DWORD>(200, timeout_ms - elapsed));
    }

    nlohmann::json req = {{"cmd", cmd}, {"payload", payload}};
    bool wrote = write_message(pipe, req);
    nlohmann::json resp;
    bool read_ok = wrote && read_message(pipe, resp);
    CloseHandle(pipe);

    if (!wrote) return fail("Failed to write IPC request");
    if (!read_ok) return fail("Failed to read IPC response");
    return resp;
}

} // namespace cl::ipc
