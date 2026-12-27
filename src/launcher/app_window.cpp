#include "launcher/app_window.h"

#include "common/log.h"

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>
#include <shellapi.h>

#include <filesystem>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace gmml {

namespace {

AppWindow* g_app_window = nullptr;

void load_ui_fonts() {
    ImGuiIO& io = ImGui::GetIO();

    wchar_t win_dir[MAX_PATH] = {};
    if (GetWindowsDirectoryW(win_dir, MAX_PATH) == 0) {
        return;
    }
    const std::filesystem::path fonts_dir = std::filesystem::path(win_dir) / L"Fonts";
    constexpr float kFontSize = 17.0f;

    auto try_add = [&](const wchar_t* filename, bool merge) -> bool {
        const auto p = fonts_dir / filename;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(p, ec)) {
            return false;
        }
        ImFontConfig cfg;
        cfg.MergeMode = merge;
        const std::string utf8_path = wide_to_utf8(p.wstring());
        return io.Fonts->AddFontFromFileTTF(utf8_path.c_str(), kFontSize, &cfg) != nullptr;
    };

    // Primary UI font (Latin / Cyrillic / Greek)
    bool has_base = try_add(L"segoeui.ttf", false) || try_add(L"arial.ttf", false);
    if (!has_base) {
        io.Fonts->AddFontDefault();
    }

    // CJK fallback (Chinese + Japanese Kana/Kanji + fullwidth punctuation)
    if (!try_add(L"msyh.ttc", true)) {
        if (!try_add(L"simhei.ttf", true)) {
            try_add(L"simsun.ttc", true);
        }
        if (!try_add(L"YuGothM.ttc", true)) {
            try_add(L"msgothic.ttc", true);
        }
    }

    // Korean Hangul fallback
    try_add(L"malgun.ttf", true);

    // Extra Unicode symbols & arrows fallback
    try_add(L"seguisym.ttf", true);
}

} // namespace

AppWindow::~AppWindow() {
    shutdown();
}

bool AppWindow::create(const std::wstring& title, int width, int height) {
    g_app_window = this;
    ImGui_ImplWin32_EnableDpiAwareness();

    wc_.cbSize        = sizeof(WNDCLASSEXW);
    wc_.style         = CS_CLASSDC;
    wc_.lpfnWndProc   = &AppWindow::wnd_proc;
    wc_.hInstance     = GetModuleHandleW(nullptr);
    wc_.hIcon         = LoadIconW(wc_.hInstance, MAKEINTRESOURCEW(101));
    wc_.hIconSm       = static_cast<HICON>(LoadImageW(
        wc_.hInstance, MAKEINTRESOURCEW(101), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    wc_.hCursor       = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc_.lpszClassName = L"GmmlLauncherWindowClass";
    RegisterClassExW(&wc_);

    hwnd_ = CreateWindowW(
        wc_.lpszClassName,
        title.c_str(),
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        width,
        height,
        nullptr,
        nullptr,
        wc_.hInstance,
        nullptr);

    if (!hwnd_) return false;

    // Enable drag-and-drop of game executables and folders onto the launcher window.
    DragAcceptFiles(hwnd_, TRUE);
    constexpr UINT kWmCopyGlobalData = 0x0049;
    ChangeWindowMessageFilterEx(hwnd_, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(hwnd_, kWmCopyGlobalData, MSGFLT_ALLOW, nullptr);

    if (!create_device_d3d()) {
        cleanup_device_d3d();
        return false;
    }

    ShowWindow(hwnd_, SW_SHOWDEFAULT);
    UpdateWindow(hwnd_);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding           = 5.0f;
    style.FrameRounding            = 4.0f;
    style.GrabRounding             = 4.0f;
    style.TabRounding              = 4.0f;
    style.ScrollbarRounding        = 4.0f;
    style.FramePadding             = ImVec2(8.0f, 5.0f);
    style.ItemSpacing              = ImVec2(8.0f, 6.0f);
    style.WindowMenuButtonPosition = ImGuiDir_None;

    ImGui_ImplWin32_Init(hwnd_);
    ImGui_ImplDX11_Init(device_, context_);
    load_ui_fonts();
    return true;
}

void AppWindow::run(const std::function<void()>& render_ui) {
    bool done = false;
    while (!done) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) {
                done = true;
            }
        }
        if (done) break;

        if (!pending_drops_.empty()) {
            auto dropped = std::move(pending_drops_);
            pending_drops_.clear();
            if (on_drop_) {
                on_drop_(dropped);
            }
        }

        if (resize_w_ != 0 && resize_h_ != 0) {
            cleanup_render_target();
            swap_chain_->ResizeBuffers(0, resize_w_, resize_h_, DXGI_FORMAT_UNKNOWN, 0);
            resize_w_ = 0;
            resize_h_ = 0;
            create_render_target();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        if (render_ui) {
            render_ui();
        }

        ImGui::Render();
        const float clear_color[4] = {0.07f, 0.08f, 0.11f, 1.0f};
        context_->OMSetRenderTargets(1, &rtv_, nullptr);
        context_->ClearRenderTargetView(rtv_, clear_color);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        swap_chain_->Present(1, 0);
    }
}

void AppWindow::shutdown() {
    if (ImGui::GetCurrentContext()) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    cleanup_device_d3d();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (wc_.lpszClassName) {
        UnregisterClassW(wc_.lpszClassName, wc_.hInstance);
        wc_.lpszClassName = nullptr;
    }
    if (g_app_window == this) {
        g_app_window = nullptr;
    }
}

bool AppWindow::create_device_d3d() {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount                        = 2;
    sd.BufferDesc.Width                   = 0;
    sd.BufferDesc.Height                  = 0;
    sd.BufferDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator   = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags                              = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow                       = hwnd_;
    sd.SampleDesc.Count                   = 1;
    sd.SampleDesc.Quality                 = 0;
    sd.Windowed                           = TRUE;
    sd.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL feature_level;
    const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
        D3D11_SDK_VERSION, &sd, &swap_chain_, &device_, &feature_level, &context_);
    if (FAILED(hr)) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
            D3D11_SDK_VERSION, &sd, &swap_chain_, &device_, &feature_level, &context_);
    }
    if (FAILED(hr)) return false;

    create_render_target();
    return true;
}

void AppWindow::cleanup_device_d3d() {
    cleanup_render_target();
    if (swap_chain_) { swap_chain_->Release(); swap_chain_ = nullptr; }
    if (context_)    { context_->Release();    context_ = nullptr; }
    if (device_)     { device_->Release();     device_ = nullptr; }
}

void AppWindow::create_render_target() {
    ID3D11Texture2D* back_buf = nullptr;
    swap_chain_->GetBuffer(0, IID_PPV_ARGS(&back_buf));
    if (back_buf) {
        device_->CreateRenderTargetView(back_buf, nullptr, &rtv_);
        back_buf->Release();
    }
}

void AppWindow::cleanup_render_target() {
    if (rtv_) { rtv_->Release(); rtv_ = nullptr; }
}

LRESULT CALLBACK AppWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) {
        return true;
    }
    switch (msg) {
        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED && g_app_window) {
                g_app_window->resize_w_ = LOWORD(lparam);
                g_app_window->resize_h_ = HIWORD(lparam);
            }
            return 0;
        case WM_DROPFILES: {
            HDROP hdrop = reinterpret_cast<HDROP>(wparam);
            const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
            if (g_app_window && count > 0) {
                for (UINT i = 0; i < count; ++i) {
                    const UINT len = DragQueryFileW(hdrop, i, nullptr, 0);
                    if (len == 0) continue;
                    std::wstring buf(len + 1, L'\0');
                    if (DragQueryFileW(hdrop, i, buf.data(), len + 1) > 0) {
                        buf.resize(len);
                        g_app_window->pending_drops_.push_back(std::move(buf));
                    }
                }
            }
            DragFinish(hdrop);
            return 0;
        }
        case WM_SYSCOMMAND:
            if ((wparam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace gmml
