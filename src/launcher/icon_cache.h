#pragma once

#include <d3d11.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace gmml {

// Lazy, asynchronous Win32 executable icon extractor & DirectX 11 texture cache.
// Icons are only extracted on demand when rows scroll into view, keeping launcher
// startup instant even with hundreds of games in the library.
class IconCache {
public:
    IconCache() = default;
    ~IconCache();

    IconCache(const IconCache&) = delete;
    IconCache& operator=(const IconCache&) = delete;

    void initialize(ID3D11Device* device);
    void shutdown();

    // Call once per frame on the UI/render thread to upload decoded icon bitmaps to DX11.
    void pump_uploads(size_t max_per_frame = 16);

    // UI-thread lookup: returns the cached SRV if ready, or schedules async extraction and returns nullptr.
    ID3D11ShaderResourceView* get_icon(const std::wstring& exe_path, const std::wstring& path_key);

private:
    enum class State : uint8_t {
        Pending = 0,
        Ready,
        Failed,
    };

    struct CacheEntry {
        State                     state = State::Pending;
        ID3D11ShaderResourceView* srv = nullptr;
    };

    struct PendingRequest {
        std::wstring path_key;
        std::wstring exe_path;
    };

    struct DecodedIcon {
        std::wstring         path_key;
        uint32_t             width = 0;
        uint32_t             height = 0;
        std::vector<uint8_t> rgba;
        bool                 ok = false;
    };

    void worker_loop();
    static DecodedIcon extract_exe_icon(const std::wstring& path_key, const std::wstring& exe_path);
    ID3D11ShaderResourceView* create_srv_from_rgba(uint32_t width, uint32_t height, const uint8_t* rgba);

    ID3D11Device* device_ = nullptr;

    // UI-thread-owned cache map
    std::unordered_map<std::wstring, CacheEntry> entries_;

    // Worker queues
    std::mutex                  req_mutex_;
    std::condition_variable     req_cv_;
    std::vector<PendingRequest> pending_;

    std::mutex                  done_mutex_;
    std::vector<DecodedIcon>    completed_;

    std::atomic<bool>           stop_{false};
    std::thread                 worker_;
};

} // namespace gmml
