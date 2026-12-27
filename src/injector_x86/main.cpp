#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <string>

// Tiny 32-bit helper invoked by x64 gmml_launcher.exe to launch an x86 GameMaker executable
// suspended, inject gmml_core_x86.dll, wait for startup hooks to install, and resume it.
// Usage: gmml_inject_x86.exe <exe_path> <dll_path> [mods_dir]
int wmain(int argc, wchar_t** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: gmml_inject_x86.exe <exe_path> <dll_path> [mods_dir]\n");
        return 1;
    }

    const std::wstring exe_path = argv[1];
    const std::wstring dll_path = argv[2];
    if (argc >= 4 && argv[3][0] != L'\0') {
        SetEnvironmentVariableW(L"GMML_MODS_DIR", argv[3]);
    }

    const std::wstring work_dir = std::filesystem::path(exe_path).parent_path().wstring();

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    std::wstring cmdline = L"\"" + exe_path + L"\"";
    if (argc >= 5 && argv[4][0] != L'\0') {
        cmdline += L" ";
        cmdline += argv[4];
    }
    if (!CreateProcessW(
            exe_path.c_str(),
            cmdline.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_SUSPENDED,
            nullptr,
            work_dir.empty() ? nullptr : work_dir.c_str(),
            &si,
            &pi)) {
        std::fprintf(stderr, "CreateProcessW failed: %lu\n", GetLastError());
        return 2;
    }

    const std::wstring ev_name = L"Local\\gmml_ready_" + std::to_wstring(pi.dwProcessId);
    HANDLE ready_ev = CreateEventW(nullptr, TRUE, FALSE, ev_name.c_str());

    const size_t bytes = (dll_path.size() + 1) * sizeof(wchar_t);
    void* remote_buf = VirtualAllocEx(pi.hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_buf) {
        std::fprintf(stderr, "VirtualAllocEx failed: %lu\n", GetLastError());
        TerminateProcess(pi.hProcess, 1);
        if (ready_ev) CloseHandle(ready_ev);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 3;
    }

    if (!WriteProcessMemory(pi.hProcess, remote_buf, dll_path.c_str(), bytes, nullptr)) {
        std::fprintf(stderr, "WriteProcessMemory failed: %lu\n", GetLastError());
        TerminateProcess(pi.hProcess, 1);
        if (ready_ev) CloseHandle(ready_ev);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 4;
    }

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    auto load_lib = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(k32, "LoadLibraryW"));
    HANDLE remote_thread = CreateRemoteThread(pi.hProcess, nullptr, 0, load_lib, remote_buf, 0, nullptr);
    if (!remote_thread) {
        std::fprintf(stderr, "CreateRemoteThread failed: %lu\n", GetLastError());
        TerminateProcess(pi.hProcess, 1);
        if (ready_ev) CloseHandle(ready_ev);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 5;
    }

    WaitForSingleObject(remote_thread, 5000);
    CloseHandle(remote_thread);
    VirtualFreeEx(pi.hProcess, remote_buf, 0, MEM_RELEASE);

    if (ready_ev) {
        WaitForSingleObject(ready_ev, 4000);
        CloseHandle(ready_ev);
    }

    ResumeThread(pi.hThread);
    std::printf("PID=%lu\n", pi.dwProcessId);
    std::fflush(stdout);

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
