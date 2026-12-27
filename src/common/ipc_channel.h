#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

namespace gmml {

using IpcMessageHandler = std::function<void(const nlohmann::json&)>;

// Named Pipe server (runs inside gmml_core DLL; accepts one launcher client at a time,
// supports reconnect seamlessly).
class IpcServer {
public:
    IpcServer() = default;
    ~IpcServer();

    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    bool start(const std::wstring& pipe_name, IpcMessageHandler on_message, std::function<void()> on_connect = nullptr);
    void stop();

    void send(const nlohmann::json& msg);
    bool is_client_connected() const { return connected_.load(); }

private:
    void worker_loop();
    void flush_outgoing_locked();

    std::wstring          pipe_name_;
    IpcMessageHandler     on_message_;
    std::function<void()> on_connect_;
    std::atomic<bool>     running_{false};
    std::atomic<bool>     connected_{false};
    std::thread           worker_;

    std::mutex            pipe_mutex_;
    void*                 pipe_handle_ = nullptr; // HANDLE
};

// Named Pipe client (runs inside gmml_launcher.exe).
class IpcClient {
public:
    IpcClient() = default;
    ~IpcClient();

    IpcClient(const IpcClient&) = delete;
    IpcClient& operator=(const IpcClient&) = delete;

    bool connect(const std::wstring& pipe_name, IpcMessageHandler on_message, uint32_t timeout_ms = 5000);
    void disconnect();

    bool send(const nlohmann::json& msg);
    bool is_connected() const { return connected_.load(); }

private:
    void read_loop();

    IpcMessageHandler on_message_;
    std::atomic<bool> running_{false};
    std::atomic<bool> connected_{false};
    std::thread       reader_;

    std::mutex        write_mutex_;
    void*             pipe_handle_ = nullptr; // HANDLE
};

} // namespace gmml
