#include "common/ipc.hpp"
#include "common/win_utils.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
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

bool write_exact_overlapped(HANDLE h, const void* buf, size_t len, HANDLE io_event, HANDLE stop_event) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    size_t sent = 0;
    while (sent < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - sent, 65536));
        DWORD written = 0;
        ResetEvent(io_event);
        OVERLAPPED ov{};
        ov.hEvent = io_event;
        if (!WriteFile(h, p + sent, chunk, &written, &ov)) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            HANDLE waits[2] = {io_event, stop_event};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w != WAIT_OBJECT_0) {
                CancelIoEx(h, &ov);
                DWORD tmp = 0;
                GetOverlappedResult(h, &ov, &tmp, TRUE);
                return false;
            }
            if (!GetOverlappedResult(h, &ov, &written, FALSE)) return false;
        }
        if (written == 0) return false;
        sent += written;
    }
    return true;
}

bool read_exact_overlapped(HANDLE h, void* buf, size_t len, HANDLE io_event, HANDLE stop_event) {
    uint8_t* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    while (got < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - got, 65536));
        DWORD read_n = 0;
        ResetEvent(io_event);
        OVERLAPPED ov{};
        ov.hEvent = io_event;
        if (!ReadFile(h, p + got, chunk, &read_n, &ov)) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            HANDLE waits[2] = {io_event, stop_event};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (w != WAIT_OBJECT_0) {
                CancelIoEx(h, &ov);
                DWORD tmp = 0;
                GetOverlappedResult(h, &ov, &tmp, TRUE);
                return false;
            }
            if (!GetOverlappedResult(h, &ov, &read_n, FALSE)) return false;
        }
        if (read_n == 0) return false;
        got += read_n;
    }
    return true;
}

bool read_message_overlapped(HANDLE h, nlohmann::json& out, HANDLE io_event, HANDLE stop_event) {
    uint32_t len = 0;
    if (!read_exact_overlapped(h, &len, sizeof(len), io_event, stop_event)) return false;
    if (len < kMinFrameBytes || len > kMaxFrameBytes) return false;
    std::string payload(len, '\0');
    if (!read_exact_overlapped(h, payload.data(), len, io_event, stop_event)) return false;
    try {
        out = nlohmann::json::parse(payload);
        return true;
    } catch (...) {
        return false;
    }
}

bool write_message_overlapped(HANDLE h, const nlohmann::json& j, HANDLE io_event, HANDLE stop_event) {
    std::vector<uint8_t> frame;
    if (!encode_frame(j, frame)) return false;
    return write_exact_overlapped(h, frame.data(), frame.size(), io_event, stop_event);
}

HANDLE create_overlapped_pipe(const std::wstring& pipe_name) {
    return CreateNamedPipeW(
        pipe_name.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
        PIPE_UNLIMITED_INSTANCES,
        65536,
        65536,
        1000,
        nullptr);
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

    HANDLE stop_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_ev) return false;

    HANDLE first_pipe = create_overlapped_pipe(pipe_name_);
    if (first_pipe == INVALID_HANDLE_VALUE) {
        CloseHandle(stop_ev);
        return false;
    }

    stop_event_ = stop_ev;
    running_.store(true);
    accept_thread_ = std::thread([this, first_pipe]() {
        HANDLE connect_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE stop_handle = static_cast<HANDLE>(stop_event_);
        HANDLE pipe = first_pipe;

        while (running_.load()) {
            if (pipe == INVALID_HANDLE_VALUE) {
                pipe = create_overlapped_pipe(pipe_name_);
                if (pipe == INVALID_HANDLE_VALUE) {
                    if (WaitForSingleObject(stop_handle, 100) == WAIT_OBJECT_0) break;
                    continue;
                }
            }

            if (!connect_ev) {
                CloseHandle(pipe);
                break;
            }

            ResetEvent(connect_ev);
            OVERLAPPED ov{};
            ov.hEvent = connect_ev;
            BOOL connected = ConnectNamedPipe(pipe, &ov);
            if (!connected) {
                DWORD err = GetLastError();
                if (err == ERROR_PIPE_CONNECTED) {
                    connected = TRUE;
                } else if (err == ERROR_IO_PENDING) {
                    HANDLE waits[2] = {connect_ev, stop_handle};
                    DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                    if (w == WAIT_OBJECT_0) {
                        DWORD transferred = 0;
                        connected = GetOverlappedResult(pipe, &ov, &transferred, FALSE);
                    } else {
                        CancelIoEx(pipe, &ov);
                        DWORD tmp = 0;
                        GetOverlappedResult(pipe, &ov, &tmp, TRUE);
                        CloseHandle(pipe);
                        pipe = INVALID_HANDLE_VALUE;
                        break;
                    }
                }
            }

            if (!running_.load()) {
                CloseHandle(pipe);
                pipe = INVALID_HANDLE_VALUE;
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
        if (connect_ev) {
            CloseHandle(connect_ev);
        }
    });
    return true;
}

void IpcServer::stop() {
    if (!running_.exchange(false)) return;
    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
    {
        std::unique_lock<std::mutex> lk(clients_mtx_);
        clients_cv_.wait(lk, [this]() { return active_clients_ == 0; });
    }
    if (stop_event_) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
}

void IpcServer::accept_loop() {}

void IpcServer::handle_client(void* pipe_handle) {
    HANDLE pipe = static_cast<HANDLE>(pipe_handle);
    HANDLE stop_handle = static_cast<HANDLE>(stop_event_);
    HANDLE io_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    if (io_ev && stop_handle) {
        while (running_.load()) {
            nlohmann::json req;
            if (!read_message_overlapped(pipe, req, io_ev, stop_handle)) {
                break;
            }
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
            if (!write_message_overlapped(pipe, resp, io_ev, stop_handle)) {
                break;
            }
        }
    }

    if (io_ev) {
        CloseHandle(io_ev);
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
}

IpcClient::IpcClient(std::wstring pipe_name) : pipe_name_(std::move(pipe_name)) {}

IpcClient::~IpcClient() {
    std::lock_guard<std::mutex> lk(mtx_);
    disconnect_locked();
}

void IpcClient::disconnect_locked() {
    if (pipe_handle_) {
        CloseHandle(static_cast<HANDLE>(pipe_handle_));
        pipe_handle_ = nullptr;
    }
}

bool IpcClient::connect_locked(uint32_t timeout_ms, std::string& out_error) {
    disconnect_locked();
    DWORD start = GetTickCount();
    while (true) {
        HANDLE pipe = CreateFileW(pipe_name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            pipe_handle_ = pipe;
            return true;
        }
        DWORD err = GetLastError();
        if (err != ERROR_PIPE_BUSY) {
            out_error = "Daemon IPC pipe unavailable (err=" + std::to_string(err) + ")";
            return false;
        }
        DWORD elapsed = GetTickCount() - start;
        if (elapsed >= timeout_ms) {
            out_error = "Daemon IPC pipe busy timeout";
            return false;
        }
        WaitNamedPipeW(pipe_name_.c_str(), std::min<DWORD>(200, timeout_ms - elapsed));
    }
}

nlohmann::json IpcClient::send_request(const std::string& cmd,
                                       const nlohmann::json& payload,
                                       uint32_t timeout_ms) {
    auto fail = [](const std::string& msg) {
        return nlohmann::json{{"ok", false}, {"error", msg}, {"data", nlohmann::json::object()}};
    };

    std::lock_guard<std::mutex> lk(mtx_);
    nlohmann::json req = {{"cmd", cmd}, {"payload", payload}};

    for (int attempt = 0; attempt < 2; ++attempt) {
        bool reused = (pipe_handle_ != nullptr);
        if (!reused) {
            std::string err;
            if (!connect_locked(timeout_ms, err)) {
                return fail(err);
            }
        }

        HANDLE pipe = static_cast<HANDLE>(pipe_handle_);
        bool wrote = write_message(pipe, req);
        nlohmann::json resp;
        bool read_ok = wrote && read_message(pipe, resp);
        if (wrote && read_ok) {
            return resp;
        }

        disconnect_locked();
        if (!reused) {
            return fail(!wrote ? "Failed to write IPC request" : "Failed to read IPC response");
        }
    }

    return fail("Failed to communicate with daemon IPC");
}

} // namespace cl::ipc
