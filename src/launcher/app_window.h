#pragma once

#include <d3d11.h>
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace gmml {

class AppWindow {
public:
    using DropCallback = std::function<void(const std::vector<std::wstring>&)>;

    AppWindow() = default;
    ~AppWindow();

    bool create(const std::wstring& title, int width, int height);
    void run(const std::function<void()>& render_ui);
    void shutdown();
    void set_drop_callback(DropCallback cb) { on_drop_ = std::move(cb); }

    HWND          hwnd() const { return hwnd_; }
    ID3D11Device* device() const { return device_; }

private:
    bool create_device_d3d();
    void cleanup_device_d3d();
    void create_render_target();
    void cleanup_render_target();

    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    HWND                    hwnd_ = nullptr;
    WNDCLASSEXW             wc_{};
    ID3D11Device*           device_ = nullptr;
    ID3D11DeviceContext*    context_ = nullptr;
    IDXGISwapChain*         swap_chain_ = nullptr;
    ID3D11RenderTargetView* rtv_ = nullptr;
    UINT                    resize_w_ = 0;
    UINT                    resize_h_ = 0;
    DropCallback            on_drop_;
    std::vector<std::wstring> pending_drops_;
};

} // namespace gmml
