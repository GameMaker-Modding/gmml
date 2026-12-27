#include "common/ipc_channel.h"

#include <windows.h>

#include <vector>

namespace gmml {

namespace {

constexpr DWORD kPipeBufferSize = 64 * 1024;

bool write_all(HANDLE h, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        DWORD written = 0;
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - sent, 65536));
        if (!WriteFile(h, data + sent, chunk, &written, nullptr)) {
            return false;
        }
        if (written == 0) return false;
        sent += written;
    }
    return true;
}

} // namespace

// ============================================================================
// IpcServer
// ============================================================================

IpcServer::~IpcServer() {
    stop();
}

bool IpcServer::start(const std::wstring& pipe_name, IpcMessageHandler on_message, std::function<void()> on_connect) {
    if (running_.exchange(true)) {
        return false;
    }
    pipe_name_  = pipe_name;
    on_message_ = std::move(on_message);
    on_connect_ = std::move(on_connect);
    worker_     = std::thread(&IpcServer::worker_loop, this);
    return true;
}

void IpcServer::stop() {
    if (!running_.exchange(false)) {
        return;
    }
    {
        std::lock_guard lock(pipe_mutex_);
        if (pipe_handle_ && pipe_handle_ != INVALID_HANDLE_VALUE) {
            CancelIoEx(static_cast<HANDLE>(pipe_handle_), nullptr);
            DisconnectNamedPipe(static_cast<HANDLE>(pipe_handle_));
            CloseHandle(static_cast<HANDLE>(pipe_handle_));
            pipe_handle_ = nullptr;
        }
    }
    // Wake ConnectNamedPipe if waiting by briefly opening the pipe
    HANDLE wake = CreateFileW(pipe_name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (wake != INVALID_HANDLE_VALUE) {
        CloseHandle(wake);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    connected_.store(false);
}

void IpcServer::send(const nlohmann::json& msg) {
    if (!connected_.load()) return;
    std::string line = msg.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    line.push_back('\n');

    std::lock_guard lock(pipe_mutex_);
    if (!pipe_handle_ || pipe_handle_ == INVALID_HANDLE_VALUE) return;
    if (!write_all(static_cast<HANDLE>(pipe_handle_), line.data(), line.size())) {
        connected_.store(false);
    }
}

void IpcServer::worker_loop() {
    while (running_.load()) {
        HANDLE h = CreateNamedPipeW(
            pipe_name_.c_str(),
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            1,
            kPipeBufferSize,
            kPipeBufferSize,
            0,
            nullptr);

        if (h == INVALID_HANDLE_VALUE) {
            Sleep(200);
            continue;
        }

        {
            std::lock_guard lock(pipe_mutex_);
            pipe_handle_ = h;
        }

        BOOL ok = ConnectNamedPipe(h, nullptr);
        if (!ok && GetLastError() != ERROR_PIPE_CONNECTED) {
            std::lock_guard lock(pipe_mutex_);
            if (pipe_handle_ == h) {
                CloseHandle(h);
                pipe_handle_ = nullptr;
            }
            continue;
        }

        if (!running_.load()) {
            break;
        }

        connected_.store(true);
        if (on_connect_) {
            on_connect_();
        }

        std::string accum;
        char buf[4096];
        while (running_.load() && connected_.load()) {
            DWORD avail = 0;
            if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
                break;
            }
            if (avail == 0) {
                Sleep(10);
                continue;
            }
            DWORD got = 0;
            if (!ReadFile(h, buf, sizeof(buf), &got, nullptr) || got == 0) {
                break;
            }
            accum.append(buf, got);
            size_t nl = 0;
            while ((nl = accum.find('\n')) != std::string::npos) {
                std::string line = accum.substr(0, nl);
                accum.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                try {
                    auto j = nlohmann::json::parse(line);
                    if (on_message_) {
                        on_message_(j);
                    }
                } catch (...) {
                    // Ignore malformed JSON line
                }
            }
        }

        connected_.store(false);
        {
            std::lock_guard lock(pipe_mutex_);
            if (pipe_handle_ == h) {
                DisconnectNamedPipe(h);
                CloseHandle(h);
                pipe_handle_ = nullptr;
            }
        }
    }
}

// ============================================================================
// IpcClient
// ============================================================================

IpcClient::~IpcClient() {
    disconnect();
}

bool IpcClient::connect(const std::wstring& pipe_name, IpcMessageHandler on_message, uint32_t timeout_ms) {
    disconnect();
    on_message_ = std::move(on_message);

    const DWORD deadline = GetTickCount() + timeout_ms;
    HANDLE h = INVALID_HANDLE_VALUE;
    while (true) {
        h = CreateFileW(
            pipe_name.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            break;
        }
        if (GetTickCount() >= deadline) {
            return false;
        }
        Sleep(50);
    }

    {
        std::lock_guard lock(write_mutex_);
        pipe_handle_ = h;
    }
    running_.store(true);
    connected_.store(true);
    reader_ = std::thread(&IpcClient::read_loop, this);
    return true;
}

void IpcClient::disconnect() {
    running_.store(false);
    connected_.store(false);
    {
        std::lock_guard lock(write_mutex_);
        if (pipe_handle_ && pipe_handle_ != INVALID_HANDLE_VALUE) {
            CancelIoEx(static_cast<HANDLE>(pipe_handle_), nullptr);
            CloseHandle(static_cast<HANDLE>(pipe_handle_));
            pipe_handle_ = nullptr;
        }
    }
    if (reader_.joinable()) {
        reader_.join();
    }
}

bool IpcClient::send(const nlohmann::json& msg) {
    if (!connected_.load()) return false;
    std::string line = msg.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    line.push_back('\n');

    std::lock_guard lock(write_mutex_);
    if (!pipe_handle_ || pipe_handle_ == INVALID_HANDLE_VALUE) return false;
    if (!write_all(static_cast<HANDLE>(pipe_handle_), line.data(), line.size())) {
        connected_.store(false);
        return false;
    }
    return true;
}

void IpcClient::read_loop() {
    HANDLE h = nullptr;
    {
        std::lock_guard lock(write_mutex_);
        h = static_cast<HANDLE>(pipe_handle_);
    }
    if (!h || h == INVALID_HANDLE_VALUE) return;

    std::string accum;
    char buf[4096];
    while (running_.load() && connected_.load()) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) {
            break;
        }
        if (avail == 0) {
            Sleep(10);
            continue;
        }
        DWORD got = 0;
        if (!ReadFile(h, buf, sizeof(buf), &got, nullptr) || got == 0) {
            break;
        }
        accum.append(buf, got);
        size_t nl = 0;
        while ((nl = accum.find('\n')) != std::string::npos) {
            std::string line = accum.substr(0, nl);
            accum.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            try {
                auto j = nlohmann::json::parse(line);
                if (on_message_) {
                    on_message_(j);
                }
            } catch (...) {
                // Ignore malformed JSON line
            }
        }
    }
    connected_.store(false);
}

} // namespace gmml
