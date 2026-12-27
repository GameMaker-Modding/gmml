#include "launcher/app_window.h"
#include "launcher/launcher_state.h"
#include "launcher/ui_main.h"

#include <objbase.h>
#include <windows.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    gmml::AppWindow window;
    if (!window.create(L"GMML — GameMaker Mod Loader", 1220, 760)) {
        MessageBoxW(nullptr, L"Failed to initialize Direct3D 11 / ImGui window.", L"GMML Launcher", MB_ICONERROR);
        if (SUCCEEDED(com_hr)) CoUninitialize();
        return 1;
    }

    gmml::LauncherState state;
    state.initialize();

    window.set_drop_callback([&state](const std::vector<std::wstring>& paths) {
        state.handle_dropped_paths(paths);
    });

    gmml::UiMain ui(state, window.hwnd(), window.device());
    window.run([&ui]() { ui.render(); });

    ui.shutdown();
    state.shutdown();
    window.shutdown();
    if (SUCCEEDED(com_hr)) CoUninitialize();
    return 0;
}
