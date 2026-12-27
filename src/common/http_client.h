#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gmml {

// Progress callback: (bytes_downloaded, total_bytes_or_0_if_unknown).
using HttpProgressCallback = std::function<void(uint64_t, uint64_t)>;

struct HttpBytesResult {
    bool                 ok = false;
    uint32_t             status_code = 0;
    std::vector<uint8_t> body;
    std::string          error;
};

struct HttpFileResult {
    bool        ok = false;
    uint32_t    status_code = 0;
    uint64_t    bytes_written = 0;
    std::string error;
};

// Apply an optional mirror prefix (e.g. "https://gh-proxy.com/") to GitHub URLs.
std::string apply_download_mirror(const std::string& url, const std::string& mirror_prefix);

// Download a URL into memory using WinHTTP (honors Windows system proxy & HTTPS redirects).
HttpBytesResult http_get_bytes(const std::string& url,
                               uint64_t max_bytes = 16ULL * 1024 * 1024,
                               HttpProgressCallback on_progress = nullptr,
                               const std::atomic<bool>* cancel_flag = nullptr,
                               std::string_view accept_header = {},
                               uint32_t timeout_ms = 15000);

// Stream a URL directly to disk using WinHTTP (honors Windows system proxy & HTTPS redirects).
HttpFileResult http_download_file(const std::string& url,
                                  const std::filesystem::path& dest_path,
                                  uint64_t max_bytes = 128ULL * 1024 * 1024,
                                  HttpProgressCallback on_progress = nullptr,
                                  const std::atomic<bool>* cancel_flag = nullptr);

// Compute lowercase hex SHA-256 using Windows BCrypt (zero third-party crypto dependencies).
std::string sha256_bytes_hex(std::span<const uint8_t> data);
std::string sha256_file_hex(const std::filesystem::path& path, std::string* out_error = nullptr);

} // namespace gmml
