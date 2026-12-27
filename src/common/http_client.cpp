#include "common/http_client.h"

#include "common/log.h"

#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>

#include <algorithm>
#include <cstdio>
#include <fstream>

namespace gmml {

namespace {

constexpr wchar_t kUserAgent[] = L"GMML/1.0 (Windows; WinHTTP)";

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) : h(handle) {}
    ~WinHttpHandle() {
        if (h) WinHttpCloseHandle(h);
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    void reset(HINTERNET next = nullptr) {
        if (h) WinHttpCloseHandle(h);
        h = next;
    }
    operator HINTERNET() const { return h; }
    explicit operator bool() const { return h != nullptr; }
};

std::string format_win32_error(DWORD err) {
    char buf[256] = {};
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_FROM_HMODULE,
        GetModuleHandleW(L"winhttp.dll"),
        err,
        MAKELANGID(LANG_ENGLISH, SUBLANG_DEFAULT),
        buf,
        static_cast<DWORD>(sizeof(buf) - 1),
        nullptr);
    std::string msg = (n > 0) ? std::string(buf, n) : ("WinHTTP error " + std::to_string(err));
    while (!msg.empty() && (msg.back() == '\r' || msg.back() == '\n' || msg.back() == ' ')) {
        msg.pop_back();
    }
    return msg + " (code " + std::to_string(err) + ")";
}

bool crack_url_w(const std::wstring& url_w,
                 INTERNET_SCHEME& out_scheme,
                 std::wstring& out_host,
                 INTERNET_PORT& out_port,
                 std::wstring& out_path) {
    URL_COMPONENTS uc{};
    uc.dwStructSize      = sizeof(uc);
    uc.dwSchemeLength    = static_cast<DWORD>(-1);
    uc.dwHostNameLength  = static_cast<DWORD>(-1);
    uc.dwUrlPathLength   = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(url_w.c_str(), static_cast<DWORD>(url_w.size()), 0, &uc)) {
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        return false;
    }
    out_scheme = uc.nScheme;
    out_host.assign(uc.lpszHostName, uc.dwHostNameLength);
    out_port = uc.nPort;
    out_path.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0 && uc.lpszExtraInfo) {
        out_path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }
    if (out_path.empty()) out_path = L"/";
    return !out_host.empty();
}

bool perform_http_get(const std::string& url,
                      uint64_t max_bytes,
                      const std::function<bool(const uint8_t*, size_t, std::string&)>& sink,
                      HttpProgressCallback on_progress,
                      const std::atomic<bool>* cancel_flag,
                      std::string_view accept_header,
                      uint32_t timeout_ms,
                      uint32_t& out_status,
                      uint64_t& out_written,
                      std::string& out_error) {
    out_status  = 0;
    out_written = 0;

    const std::wstring url_w = utf8_to_wide(url);
    INTERNET_SCHEME scheme = INTERNET_SCHEME_HTTPS;
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;
    if (!crack_url_w(url_w, scheme, host, port, path)) {
        out_error = "Invalid HTTP/HTTPS URL: " + url;
        return false;
    }

    // Prefer AUTOMATIC_PROXY (honors Windows system proxy / PAC cleanly), with fallback to DEFAULT_PROXY.
    WinHttpHandle session(WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        session.reset(WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    }
    if (!session) {
        out_error = "WinHttpOpen failed: " + format_win32_error(GetLastError());
        return false;
    }

    const int t_ms  = static_cast<int>(timeout_ms > 0 ? timeout_ms : 15000);
    const int rw_ms = std::max(t_ms, 30000);
    WinHttpSetTimeouts(session, t_ms, t_ms, rw_ms, rw_ms);
    DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy));

    WinHttpHandle connect(WinHttpConnect(session, host.c_str(), port, 0));
    if (!connect) {
        out_error = "WinHttpConnect failed: " + format_win32_error(GetLastError());
        return false;
    }

    const DWORD req_flags = (scheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle request(WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, req_flags));
    if (!request) {
        out_error = "WinHttpOpenRequest failed: " + format_win32_error(GetLastError());
        return false;
    }

    // Enable gzip/deflate decompression transparently if supported.
    DWORD decomp = WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
    WinHttpSetOption(request, WINHTTP_OPTION_DECOMPRESSION, &decomp, sizeof(decomp));

    std::wstring extra_headers;
    if (!accept_header.empty()) {
        extra_headers = L"Accept: " + utf8_to_wide(std::string(accept_header)) + L"\r\n";
    }
    const wchar_t* hdr_ptr = extra_headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : extra_headers.c_str();
    const DWORD    hdr_len = extra_headers.empty() ? 0 : static_cast<DWORD>(extra_headers.size());

    if (!WinHttpSendRequest(request, hdr_ptr, hdr_len,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
        out_error = "HTTP request failed: " + format_win32_error(GetLastError());
        return false;
    }

    if (!WinHttpReceiveResponse(request, nullptr)) {
        out_error = "HTTP response failed: " + format_win32_error(GetLastError());
        return false;
    }

    DWORD status_code = 0;
    DWORD status_len  = sizeof(status_code);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_len, WINHTTP_NO_HEADER_INDEX)) {
        out_status = status_code;
    }
    if (out_status < 200 || out_status >= 300) {
        out_error = "HTTP " + std::to_string(out_status) + " while fetching " + url;
        return false;
    }

    uint64_t content_length = 0;
    wchar_t cl_buf[64] = {};
    DWORD cl_bytes = sizeof(cl_buf);
    if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_LENGTH,
                            WINHTTP_HEADER_NAME_BY_INDEX, cl_buf, &cl_bytes, WINHTTP_NO_HEADER_INDEX)) {
        try {
            content_length = std::stoull(wide_to_utf8(cl_buf));
        } catch (...) {
            content_length = 0;
        }
    }
    if (content_length > max_bytes) {
        out_error = "Response size exceeds maximum allowed limit";
        return false;
    }

    std::vector<uint8_t> chunk(64 * 1024);
    uint64_t total_read = 0;
    if (on_progress) on_progress(0, content_length);

    for (;;) {
        if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
            out_error = "Download cancelled";
            return false;
        }

        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request, &avail)) {
            out_error = "WinHttpQueryDataAvailable failed: " + format_win32_error(GetLastError());
            return false;
        }
        if (avail == 0) break;

        while (avail > 0) {
            if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
                out_error = "Download cancelled";
                return false;
            }
            const DWORD want = static_cast<DWORD>(std::min<uint64_t>(avail, chunk.size()));
            DWORD got = 0;
            if (!WinHttpReadData(request, chunk.data(), want, &got)) {
                out_error = "WinHttpReadData failed: " + format_win32_error(GetLastError());
                return false;
            }
            if (got == 0) {
                avail = 0;
                break;
            }
            total_read += got;
            if (total_read > max_bytes) {
                out_error = "Download exceeded maximum allowed size limit";
                return false;
            }
            if (!sink(chunk.data(), got, out_error)) {
                return false;
            }
            avail -= got;
            if (on_progress) on_progress(total_read, content_length);
        }
    }

    out_written = total_read;
    return true;
}

std::string bytes_to_hex_lower(const uint8_t* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2]     = kHex[(data[i] >> 4) & 0xF];
        out[i * 2 + 1] = kHex[data[i] & 0xF];
    }
    return out;
}

struct BCryptSha256 {
    BCRYPT_ALG_HANDLE  alg  = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::vector<uint8_t> hash_obj;

    ~BCryptSha256() {
        if (hash) BCryptDestroyHash(hash);
        if (alg)  BCryptCloseAlgorithmProvider(alg, 0);
    }

    bool init() {
        if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
            return false;
        }
        DWORD obj_len = 0;
        DWORD cb = 0;
        if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&obj_len),
                              sizeof(obj_len), &cb, 0) != 0) {
            return false;
        }
        hash_obj.resize(obj_len);
        return BCryptCreateHash(alg, &hash, hash_obj.data(), obj_len, nullptr, 0, 0) == 0;
    }

    bool update(const uint8_t* data, size_t len) {
        if (len == 0) return true;
        return BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0) == 0;
    }

    std::string finish() {
        uint8_t digest[32] = {};
        if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) {
            return {};
        }
        return bytes_to_hex_lower(digest, sizeof(digest));
    }
};

} // namespace

std::string apply_download_mirror(const std::string& url, const std::string& mirror_prefix) {
    if (mirror_prefix.empty()) return url;
    // Only rewrite GitHub URLs so local/custom non-GitHub URLs remain untouched.
    const bool is_github =
        url.rfind("https://github.com/", 0) == 0 ||
        url.rfind("https://raw.githubusercontent.com/", 0) == 0 ||
        url.rfind("https://gamemaker-modding.github.io/", 0) == 0;
    if (!is_github) return url;

    std::string prefix = mirror_prefix;
    while (!prefix.empty() && prefix.back() == ' ') prefix.pop_back();
    if (prefix.empty()) return url;
    if (prefix.back() != '/') prefix.push_back('/');
    return prefix + url;
}

HttpBytesResult http_get_bytes(const std::string& url,
                               uint64_t max_bytes,
                               HttpProgressCallback on_progress,
                               const std::atomic<bool>* cancel_flag,
                               std::string_view accept_header,
                               uint32_t timeout_ms) {
    HttpBytesResult res;
    uint64_t written = 0;
    auto sink = [&](const uint8_t* ptr, size_t n, std::string&) -> bool {
        res.body.insert(res.body.end(), ptr, ptr + n);
        return true;
    };
    res.ok = perform_http_get(url, max_bytes, sink, std::move(on_progress), cancel_flag,
                              accept_header, timeout_ms, res.status_code, written, res.error);
    if (!res.ok) res.body.clear();
    return res;
}

HttpFileResult http_download_file(const std::string& url,
                                  const std::filesystem::path& dest_path,
                                  uint64_t max_bytes,
                                  HttpProgressCallback on_progress,
                                  const std::atomic<bool>* cancel_flag) {
    HttpFileResult res;
    std::error_code ec;
    if (!dest_path.parent_path().empty()) {
        std::filesystem::create_directories(dest_path.parent_path(), ec);
    }

    std::ofstream fout(dest_path, std::ios::binary | std::ios::trunc);
    if (!fout) {
        res.error = "Cannot create destination file: " + wide_to_utf8(dest_path.wstring());
        return res;
    }

    auto sink = [&](const uint8_t* ptr, size_t n, std::string& err) -> bool {
        fout.write(reinterpret_cast<const char*>(ptr), static_cast<std::streamsize>(n));
        if (!fout) {
            err = "Failed writing downloaded data to disk";
            return false;
        }
        return true;
    };

    res.ok = perform_http_get(url, max_bytes, sink, std::move(on_progress), cancel_flag,
                              {}, 15000, res.status_code, res.bytes_written, res.error);
    fout.close();
    if (!res.ok) {
        std::filesystem::remove(dest_path, ec);
    }
    return res;
}

std::string sha256_bytes_hex(std::span<const uint8_t> data) {
    BCryptSha256 ctx;
    if (!ctx.init() || !ctx.update(data.data(), data.size())) return {};
    return ctx.finish();
}

std::string sha256_file_hex(const std::filesystem::path& path, std::string* out_error) {
    std::ifstream fin(path, std::ios::binary);
    if (!fin) {
        if (out_error) *out_error = "Failed to open file for SHA-256: " + wide_to_utf8(path.wstring());
        return {};
    }
    BCryptSha256 ctx;
    if (!ctx.init()) {
        if (out_error) *out_error = "Failed to initialize BCrypt SHA-256 provider";
        return {};
    }
    std::vector<uint8_t> buf(64 * 1024);
    while (fin) {
        fin.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const auto got = static_cast<size_t>(fin.gcount());
        if (got > 0 && !ctx.update(buf.data(), got)) {
            if (out_error) *out_error = "BCryptHashData failed";
            return {};
        }
    }
    std::string hex = ctx.finish();
    if (hex.empty() && out_error) {
        *out_error = "BCryptFinishHash failed";
    }
    return hex;
}

} // namespace gmml
