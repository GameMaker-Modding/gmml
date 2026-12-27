#include "core/core_app.h"

#include <windows.h>

namespace {

HMODULE g_dll_module = nullptr;

DWORD WINAPI gmml_bootstrap_thread(LPVOID) {
    gmml::CoreApp::instance().initialize(g_dll_module);
    return 0;
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    (void)lpvReserved;
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_dll_module = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
        HANDLE thread = CreateThread(nullptr, 0, gmml_bootstrap_thread, nullptr, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
        }
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (lpvReserved == nullptr) {
            gmml::CoreApp::instance().shutdown();
        }
    }
    return TRUE;
}
