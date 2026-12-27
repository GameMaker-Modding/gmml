#include "launcher/icon_cache.h"

#include <objbase.h>
#include <shellapi.h>
#include <windows.h>

#include <algorithm>
#include <cstring>

namespace gmml {

namespace {

constexpr uint32_t kIconPx = 32;

bool decode_hicon_to_rgba(HICON hicon, uint32_t size, std::vector<uint8_t>& out_rgba) {
    if (!hicon || size == 0) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = static_cast<LONG>(size);
    bmi.bmiHeader.biHeight      = -static_cast<LONG>(size); // top-down
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    void* bits_ptr = nullptr;
    HBITMAP dib = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits_ptr, nullptr, 0);
    ReleaseDC(nullptr, screen_dc);

    if (!mem_dc || !dib || !bits_ptr) {
        if (dib) DeleteObject(dib);
        if (mem_dc) DeleteDC(mem_dc);
        return false;
    }

    HGDIOBJ old_bmp = SelectObject(mem_dc, dib);
    const size_t pixel_count = static_cast<size_t>(size) * size;
    const size_t byte_count  = pixel_count * 4;
    auto* bits = static_cast<uint8_t*>(bits_ptr);

    // Pass 1: draw onto transparent black background.
    std::memset(bits, 0, byte_count);
    const BOOL ok1 = DrawIconEx(mem_dc, 0, 0, hicon, static_cast<int>(size), static_cast<int>(size),
                                0, nullptr, DI_NORMAL);
    if (!ok1) {
        SelectObject(mem_dc, old_bmp);
        DeleteObject(dib);
        DeleteDC(mem_dc);
        return false;
    }

    bool has_alpha = false;
    for (size_t i = 0; i < pixel_count; ++i) {
        if (bits[i * 4 + 3] != 0) {
            has_alpha = true;
            break;
        }
    }

    out_rgba.resize(byte_count);

    if (has_alpha) {
        // 32-bit ARGB icon: un-premultiply RGB from black background and swizzle BGRA -> RGBA.
        for (size_t i = 0; i < pixel_count; ++i) {
            uint32_t b = bits[i * 4 + 0];
            uint32_t g = bits[i * 4 + 1];
            uint32_t r = bits[i * 4 + 2];
            uint32_t a = bits[i * 4 + 3];
            if (a > 0 && a < 255) {
                r = std::min<uint32_t>(255, (r * 255 + a / 2) / a);
                g = std::min<uint32_t>(255, (g * 255 + a / 2) / a);
                b = std::min<uint32_t>(255, (b * 255 + a / 2) / a);
            }
            out_rgba[i * 4 + 0] = static_cast<uint8_t>(r);
            out_rgba[i * 4 + 1] = static_cast<uint8_t>(g);
            out_rgba[i * 4 + 2] = static_cast<uint8_t>(b);
            out_rgba[i * 4 + 3] = static_cast<uint8_t>(a);
        }
    } else {
        // Legacy non-alpha icon (common in GM8 executables): recover exact transparency by comparing
        // Pass 1 (on black) against Pass 2 (on white).
        std::vector<uint8_t> on_black(bits, bits + byte_count);
        for (size_t i = 0; i < pixel_count; ++i) {
            bits[i * 4 + 0] = 255;
            bits[i * 4 + 1] = 255;
            bits[i * 4 + 2] = 255;
            bits[i * 4 + 3] = 0;
        }
        DrawIconEx(mem_dc, 0, 0, hicon, static_cast<int>(size), static_cast<int>(size),
                   0, nullptr, DI_NORMAL);

        for (size_t i = 0; i < pixel_count; ++i) {
            const int b1 = on_black[i * 4 + 0];
            const int g1 = on_black[i * 4 + 1];
            const int r1 = on_black[i * 4 + 2];
            const int b2 = bits[i * 4 + 0];
            const int g2 = bits[i * 4 + 1];
            const int r2 = bits[i * 4 + 2];

            const int diff = ((r2 - r1) + (g2 - g1) + (b2 - b1)) / 3;
            const int a    = std::clamp(255 - diff, 0, 255);
            int r = r1, g = g1, b = b1;
            if (a > 0 && a < 255) {
                r = std::clamp((r * 255 + a / 2) / a, 0, 255);
                g = std::clamp((g * 255 + a / 2) / a, 0, 255);
                b = std::clamp((b * 255 + a / 2) / a, 0, 255);
            } else if (a == 0) {
                r = g = b = 0;
            }
            out_rgba[i * 4 + 0] = static_cast<uint8_t>(r);
            out_rgba[i * 4 + 1] = static_cast<uint8_t>(g);
            out_rgba[i * 4 + 2] = static_cast<uint8_t>(b);
            out_rgba[i * 4 + 3] = static_cast<uint8_t>(a);
        }
    }

    SelectObject(mem_dc, old_bmp);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    return true;
}

} // namespace

IconCache::~IconCache() {
    shutdown();
}

void IconCache::initialize(ID3D11Device* device) {
    shutdown();
    device_ = device;
    if (!device_) return;

    stop_.store(false);
    worker_ = std::thread(&IconCache::worker_loop, this);
}

void IconCache::shutdown() {
    stop_.store(true);
    req_cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }

    {
        std::lock_guard lock(req_mutex_);
        pending_.clear();
    }
    {
        std::lock_guard lock(done_mutex_);
        completed_.clear();
    }

    for (auto& [key, entry] : entries_) {
        if (entry.srv) {
            entry.srv->Release();
            entry.srv = nullptr;
        }
    }
    entries_.clear();
    device_ = nullptr;
}

void IconCache::pump_uploads(size_t max_per_frame) {
    if (!device_) return;

    std::vector<DecodedIcon> batch;
    {
        std::lock_guard lock(done_mutex_);
        if (completed_.empty()) return;
        const size_t n = std::min(max_per_frame, completed_.size());
        batch.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            batch.push_back(std::move(completed_.back()));
            completed_.pop_back();
        }
    }

    for (auto& item : batch) {
        auto it = entries_.find(item.path_key);
        if (it == entries_.end()) continue;

        if (!item.ok || item.rgba.empty()) {
            it->second.state = State::Failed;
            continue;
        }

        ID3D11ShaderResourceView* srv = create_srv_from_rgba(item.width, item.height, item.rgba.data());
        if (srv) {
            if (it->second.srv) it->second.srv->Release();
            it->second.srv   = srv;
            it->second.state = State::Ready;
        } else {
            it->second.state = State::Failed;
        }
    }
}

ID3D11ShaderResourceView* IconCache::get_icon(const std::wstring& exe_path, const std::wstring& path_key) {
    if (!device_ || path_key.empty()) return nullptr;

    auto it = entries_.find(path_key);
    if (it != entries_.end()) {
        return it->second.state == State::Ready ? it->second.srv : nullptr;
    }

    entries_.emplace(path_key, CacheEntry{State::Pending, nullptr});
    {
        std::lock_guard lock(req_mutex_);
        pending_.push_back(PendingRequest{path_key, exe_path});
    }
    req_cv_.notify_one();
    return nullptr;
}

void IconCache::worker_loop() {
    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    while (true) {
        PendingRequest req;
        {
            std::unique_lock lock(req_mutex_);
            req_cv_.wait(lock, [this]() { return stop_.load() || !pending_.empty(); });
            if (stop_.load()) break;
            // LIFO: prioritize icons for rows currently visible on screen.
            req = std::move(pending_.back());
            pending_.pop_back();
        }

        DecodedIcon decoded = extract_exe_icon(req.path_key, req.exe_path);
        {
            std::lock_guard lock(done_mutex_);
            completed_.push_back(std::move(decoded));
        }
    }

    if (SUCCEEDED(com_hr)) {
        CoUninitialize();
    }
}

IconCache::DecodedIcon IconCache::extract_exe_icon(const std::wstring& path_key, const std::wstring& exe_path) {
    DecodedIcon out;
    out.path_key = path_key;

    HICON hicon_large = nullptr;
    HICON hicon_small = nullptr;
    HICON chosen = nullptr;

    if (ExtractIconExW(exe_path.c_str(), 0, &hicon_large, &hicon_small, 1) > 0) {
        chosen = hicon_large ? hicon_large : hicon_small;
    }

    SHFILEINFOW sfi{};
    if (!chosen) {
        if (SHGetFileInfoW(exe_path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON)) {
            chosen = sfi.hIcon;
        }
    }

    if (chosen && decode_hicon_to_rgba(chosen, kIconPx, out.rgba)) {
        out.width  = kIconPx;
        out.height = kIconPx;
        out.ok     = true;
    }

    if (hicon_large) DestroyIcon(hicon_large);
    if (hicon_small) DestroyIcon(hicon_small);
    if (sfi.hIcon)   DestroyIcon(sfi.hIcon);
    return out;
}

ID3D11ShaderResourceView* IconCache::create_srv_from_rgba(uint32_t width, uint32_t height, const uint8_t* rgba) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width            = width;
    desc.Height           = height;
    desc.MipLevels        = 1;
    desc.ArraySize        = 1;
    desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage            = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem     = rgba;
    init.SysMemPitch = width * 4;

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(device_->CreateTexture2D(&desc, &init, &tex)) || !tex) {
        return nullptr;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format                    = desc.Format;
    srv_desc.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MostDetailedMip = 0;
    srv_desc.Texture2D.MipLevels       = 1;

    ID3D11ShaderResourceView* srv = nullptr;
    device_->CreateShaderResourceView(tex, &srv_desc, &srv);
    tex->Release();
    return srv;
}

} // namespace gmml
