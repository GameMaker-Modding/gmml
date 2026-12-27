#include "launcher/process_launcher.h"

#include "common/log.h"

#include <nlohmann/json.hpp>

#include <windows.h>
#include <fdi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace gmml {

namespace {

// ============================================================================
// GMS1 Single-Executable (Microsoft IExpress / CABINET) in-memory extractor
// ============================================================================

struct SfxExtractResult {
    bool         ok = false;
    std::wstring inner_exe_path;
    std::wstring inner_args;
    std::string  error;
};

struct FdiStreamHandle {
    bool   is_mem = false;
    size_t mem_pos = 0;
    HANDLE file = INVALID_HANDLE_VALUE;
};

struct FdiExtractContext {
    std::filesystem::path    dest_dir;
    std::vector<std::wstring> extracted_exes;
};

thread_local const uint8_t* t_fdi_cab_data = nullptr;
thread_local size_t         t_fdi_cab_size = 0;

FNALLOC(fdi_alloc) {
    return std::malloc(cb);
}

FNFREE(fdi_free) {
    std::free(pv);
}

FNOPEN(fdi_open) {
    (void)pszFile;
    (void)oflag;
    (void)pmode;
    if (!t_fdi_cab_data || t_fdi_cab_size == 0) {
        return -1;
    }
    auto* h = new FdiStreamHandle{true, 0, INVALID_HANDLE_VALUE};
    return reinterpret_cast<INT_PTR>(h);
}

FNREAD(fdi_read) {
    auto* h = reinterpret_cast<FdiStreamHandle*>(hf);
    if (!h || !h->is_mem || !t_fdi_cab_data) return 0;
    if (h->mem_pos >= t_fdi_cab_size) return 0;
    const size_t avail = t_fdi_cab_size - h->mem_pos;
    const size_t n = std::min<size_t>(avail, cb);
    std::memcpy(pv, t_fdi_cab_data + h->mem_pos, n);
    h->mem_pos += n;
    return static_cast<UINT>(n);
}

FNWRITE(fdi_write) {
    auto* h = reinterpret_cast<FdiStreamHandle*>(hf);
    if (!h || h->is_mem || h->file == INVALID_HANDLE_VALUE) return static_cast<UINT>(-1);
    DWORD written = 0;
    if (!WriteFile(h->file, pv, cb, &written, nullptr)) {
        return static_cast<UINT>(-1);
    }
    return static_cast<UINT>(written);
}

FNCLOSE(fdi_close) {
    auto* h = reinterpret_cast<FdiStreamHandle*>(hf);
    if (!h) return -1;
    if (!h->is_mem && h->file != INVALID_HANDLE_VALUE) {
        CloseHandle(h->file);
    }
    delete h;
    return 0;
}

FNSEEK(fdi_seek) {
    auto* h = reinterpret_cast<FdiStreamHandle*>(hf);
    if (!h || !h->is_mem) return -1;
    int64_t next = 0;
    if (seektype == SEEK_SET) {
        next = dist;
    } else if (seektype == SEEK_CUR) {
        next = static_cast<int64_t>(h->mem_pos) + dist;
    } else if (seektype == SEEK_END) {
        next = static_cast<int64_t>(t_fdi_cab_size) + dist;
    } else {
        return -1;
    }
    if (next < 0) next = 0;
    if (static_cast<size_t>(next) > t_fdi_cab_size) next = static_cast<int64_t>(t_fdi_cab_size);
    h->mem_pos = static_cast<size_t>(next);
    return static_cast<long>(h->mem_pos);
}

std::wstring cab_name_to_wide(const char* name, USHORT attribs) {
    if (!name || !*name) return {};
    const UINT cp = (attribs & _A_NAME_IS_UTF) ? CP_UTF8 : CP_ACP;
    const int len = MultiByteToWideChar(cp, 0, name, -1, nullptr, 0);
    if (len <= 1) return {};
    std::wstring out(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(cp, 0, name, -1, out.data(), len);
    return out;
}

FNFDINOTIFY(fdi_notify) {
    auto* ctx = static_cast<FdiExtractContext*>(pfdin->pv);
    switch (fdint) {
        case fdintCOPY_FILE: {
            if (!ctx || !pfdin->psz1) return 0;
            std::wstring rel_w = cab_name_to_wide(pfdin->psz1, pfdin->attribs);
            if (rel_w.empty()) return 0;

            std::filesystem::path rel_p(rel_w);
            if (rel_p.is_absolute()) return 0;
            for (const auto& part : rel_p) {
                if (part == L"..") return 0;
            }

            std::filesystem::path full_p = (ctx->dest_dir / rel_p).lexically_normal();
            std::error_code ec;
            std::filesystem::create_directories(full_p.parent_path(), ec);

            HANDLE f = CreateFileW(
                full_p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f == INVALID_HANDLE_VALUE) {
                return -1;
            }

            auto ext = full_p.extension().wstring();
            std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
            if (ext == L".exe") {
                ctx->extracted_exes.push_back(full_p.wstring());
            }

            auto* h = new FdiStreamHandle{false, 0, f};
            return reinterpret_cast<INT_PTR>(h);
        }
        case fdintCLOSE_FILE_INFO: {
            auto* h = reinterpret_cast<FdiStreamHandle*>(pfdin->hf);
            if (h) {
                if (!h->is_mem && h->file != INVALID_HANDLE_VALUE) {
                    CloseHandle(h->file);
                }
                delete h;
            }
            return TRUE;
        }
        case fdintNEXT_CABINET:
            return -1; // single embedded cabinet only
        default:
            return 0;
    }
}

uint64_t fnv1a_64_bytes(uint64_t h, const void* ptr, size_t len) {
    const auto* p = static_cast<const uint8_t*>(ptr);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

std::wstring make_sfx_cache_dir(const std::wstring& exe_path) {
    wchar_t tmp_dir[MAX_PATH] = {};
    if (GetTempPathW(MAX_PATH, tmp_dir) == 0) return {};

    std::wstring low = exe_path;
    std::transform(low.begin(), low.end(), low.begin(), ::towlower);

    uint64_t h = 14695981039346656037ULL;
    h = fnv1a_64_bytes(h, low.data(), low.size() * sizeof(wchar_t));

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(exe_path.c_str(), GetFileExInfoStandard, &fad)) {
        h = fnv1a_64_bytes(h, &fad.nFileSizeLow, sizeof(fad.nFileSizeLow));
        h = fnv1a_64_bytes(h, &fad.nFileSizeHigh, sizeof(fad.nFileSizeHigh));
        h = fnv1a_64_bytes(h, &fad.ftLastWriteTime, sizeof(fad.ftLastWriteTime));
    }

    wchar_t hex[32] = {};
    std::swprintf(hex, 32, L"%016llx", static_cast<unsigned long long>(h));
    return (std::filesystem::path(tmp_dir) / L"gmml_sfx" / hex).wstring();
}

void parse_runprogram_cmd(const std::string& raw, std::wstring& out_exe_rel, std::wstring& out_args) {
    std::string s = raw;
    while (!s.empty() && (s.back() == '\0' || s.back() == ' ' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    size_t start = 0;
    while (start < s.size() && (s[start] == ' ' || s[start] == '\t')) ++start;
    s = s.substr(start);
    if (s.empty() || s == "<None>") return;

    std::string exe_part;
    std::string args_part;
    if (s.front() == '"') {
        const size_t close = s.find('"', 1);
        if (close != std::string::npos) {
            exe_part  = s.substr(1, close - 1);
            args_part = s.substr(close + 1);
        } else {
            exe_part = s.substr(1);
        }
    } else {
        const size_t sp = s.find(' ');
        if (sp != std::string::npos) {
            exe_part  = s.substr(0, sp);
            args_part = s.substr(sp + 1);
        } else {
            exe_part = s;
        }
    }
    while (!args_part.empty() && args_part.front() == ' ') args_part.erase(args_part.begin());

    auto to_w = [](const std::string& str) -> std::wstring {
        if (str.empty()) return {};
        const int n = MultiByteToWideChar(CP_ACP, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
        if (n <= 0) return {};
        std::wstring w(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_ACP, 0, str.data(), static_cast<int>(str.size()), w.data(), n);
        return w;
    };
    out_exe_rel = to_w(exe_part);
    out_args    = to_w(args_part);
}

SfxExtractResult extract_iexpress_sfx(const std::wstring& exe_path) {
    SfxExtractResult out;
    const std::wstring cache_dir_w = make_sfx_cache_dir(exe_path);
    if (cache_dir_w.empty()) {
        out.error = "Failed to determine temporary extraction directory for GMS1 SFX";
        return out;
    }

    const std::filesystem::path cache_dir(cache_dir_w);
    const std::filesystem::path stamp_path = cache_dir / L".gmml_sfx_ok";

    // Fast path: reuse previously extracted directory if valid stamp & inner exe exist.
    {
        std::ifstream fin(stamp_path);
        if (fin) {
            std::string rel_exe_utf8;
            std::string args_utf8;
            std::getline(fin, rel_exe_utf8);
            std::getline(fin, args_utf8);
            if (!rel_exe_utf8.empty()) {
                const auto cand = cache_dir / utf8_to_wide(rel_exe_utf8);
                std::error_code ec;
                if (std::filesystem::is_regular_file(cand, ec)) {
                    out.ok             = true;
                    out.inner_exe_path = cand.wstring();
                    out.inner_args     = utf8_to_wide(args_utf8);
                    return out;
                }
            }
        }
    }

    HMODULE hmod = LoadLibraryExW(
        exe_path.c_str(), nullptr,
        LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!hmod) {
        out.error = "Failed to open GMS1 SFX resources (err=" + std::to_string(GetLastError()) + ")";
        return out;
    }

    std::wstring run_exe_rel;
    std::wstring run_args;
    if (HRSRC hrun = FindResourceW(hmod, L"RUNPROGRAM", MAKEINTRESOURCEW(10))) {
        const DWORD sz = SizeofResource(hmod, hrun);
        if (HGLOBAL hg = LoadResource(hmod, hrun)) {
            if (const auto* p = static_cast<const char*>(LockResource(hg)); p && sz > 0) {
                parse_runprogram_cmd(std::string(p, sz), run_exe_rel, run_args);
            }
        }
    }

    HRSRC hcab = FindResourceW(hmod, L"CABINET", MAKEINTRESOURCEW(10));
    const DWORD cab_sz = hcab ? SizeofResource(hmod, hcab) : 0;
    HGLOBAL hcab_gl = hcab ? LoadResource(hmod, hcab) : nullptr;
    const auto* cab_data = hcab_gl ? static_cast<const uint8_t*>(LockResource(hcab_gl)) : nullptr;

    if (!cab_data || cab_sz < 36) {
        FreeLibrary(hmod);
        out.error = "GMS1 SFX is missing a valid CABINET resource";
        return out;
    }

    std::error_code ec;
    std::filesystem::create_directories(cache_dir, ec);

    ERF erf{};
    HFDI hfdi = FDICreate(fdi_alloc, fdi_free, fdi_open, fdi_read, fdi_write, fdi_close, fdi_seek, cpuUNKNOWN, &erf);
    if (!hfdi) {
        FreeLibrary(hmod);
        out.error = "FDICreate failed (erf=" + std::to_string(erf.erfOper) + ")";
        return out;
    }

    FdiExtractContext ctx;
    ctx.dest_dir = cache_dir;
    t_fdi_cab_data = cab_data;
    t_fdi_cab_size = cab_sz;

    char cab_name[] = "inner.cab";
    char cab_path[] = "";
    const BOOL copied = FDICopy(hfdi, cab_name, cab_path, 0, fdi_notify, nullptr, &ctx);

    t_fdi_cab_data = nullptr;
    t_fdi_cab_size = 0;
    FDIDestroy(hfdi);
    FreeLibrary(hmod);

    if (!copied) {
        out.error = "Failed to extract GMS1 SFX CABINET (erf=" + std::to_string(erf.erfOper) + ")";
        return out;
    }

    std::filesystem::path chosen_exe;
    if (!run_exe_rel.empty()) {
        const auto cand = cache_dir / run_exe_rel;
        if (std::filesystem::is_regular_file(cand, ec)) {
            chosen_exe = cand;
        }
    }
    if (chosen_exe.empty()) {
        for (const auto& candidate : ctx.extracted_exes) {
            auto info = inspect_pe_file(candidate);
            if (info.valid && info.detected_kind != GMRuntimeKind::Unknown) {
                chosen_exe = candidate;
                break;
            }
        }
    }
    if (chosen_exe.empty() && !ctx.extracted_exes.empty()) {
        chosen_exe = ctx.extracted_exes.front();
    }

    if (chosen_exe.empty()) {
        out.error = "No executable found inside GMS1 SFX CABINET";
        return out;
    }

    // Record completion stamp so subsequent launches skip re-extraction.
    const std::filesystem::path rel_chosen = std::filesystem::relative(chosen_exe, cache_dir, ec);
    if (!ec && !rel_chosen.empty()) {
        std::ofstream fout(stamp_path, std::ios::trunc);
        if (fout) {
            fout << wide_to_utf8(rel_chosen.wstring()) << "\n"
                 << wide_to_utf8(run_args) << "\n";
        }
    }

    out.ok             = true;
    out.inner_exe_path = chosen_exe.wstring();
    out.inner_args     = run_args;
    return out;
}

LaunchResult launch_x64_direct(const std::wstring& exe_path,
                               const std::wstring& dll_path,
                               const std::wstring& mods_dir,
                               const std::wstring& extra_args) {
    LaunchResult res;
    res.arch = PeArch::X64;

    if (!std::filesystem::exists(dll_path)) {
        res.error = "Missing x64 core DLL: " + wide_to_utf8(dll_path);
        return res;
    }

    if (!mods_dir.empty()) {
        SetEnvironmentVariableW(L"GMML_MODS_DIR", mods_dir.c_str());
    }

    const std::wstring work_dir = std::filesystem::path(exe_path).parent_path().wstring();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    std::wstring cmdline = L"\"" + exe_path + L"\"";
    if (!extra_args.empty()) {
        cmdline += L" " + extra_args;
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
        res.error = "CreateProcessW failed (err=" + std::to_string(GetLastError()) + ")";
        return res;
    }

    const std::wstring ev_name = L"Local\\gmml_ready_" + std::to_wstring(pi.dwProcessId);
    HANDLE ready_ev = CreateEventW(nullptr, TRUE, FALSE, ev_name.c_str());

    const size_t bytes = (dll_path.size() + 1) * sizeof(wchar_t);
    void* remote_buf = VirtualAllocEx(pi.hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote_buf || !WriteProcessMemory(pi.hProcess, remote_buf, dll_path.c_str(), bytes, nullptr)) {
        res.error = "Failed to write DLL path into target x64 process";
        TerminateProcess(pi.hProcess, 1);
        if (ready_ev) CloseHandle(ready_ev);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return res;
    }

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    auto load_lib = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(k32, "LoadLibraryW"));
    HANDLE remote_thread = CreateRemoteThread(pi.hProcess, nullptr, 0, load_lib, remote_buf, 0, nullptr);
    if (!remote_thread) {
        res.error = "CreateRemoteThread failed (err=" + std::to_string(GetLastError()) + ")";
        TerminateProcess(pi.hProcess, 1);
        if (ready_ev) CloseHandle(ready_ev);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return res;
    }

    WaitForSingleObject(remote_thread, 5000);
    CloseHandle(remote_thread);
    VirtualFreeEx(pi.hProcess, remote_buf, 0, MEM_RELEASE);

    if (ready_ev) {
        WaitForSingleObject(ready_ev, 4000);
        CloseHandle(ready_ev);
    }

    ResumeThread(pi.hThread);
    res.ok  = true;
    res.pid = pi.dwProcessId;

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return res;
}

LaunchResult launch_x86_via_helper(const std::wstring& exe_path,
                                   const std::wstring& helper_path,
                                   const std::wstring& dll_path,
                                   const std::wstring& mods_dir,
                                   const std::wstring& extra_args) {
    LaunchResult res;
    res.arch = PeArch::X86;

    if (!std::filesystem::exists(helper_path)) {
        res.error = "Missing x86 helper executable: " + wide_to_utf8(helper_path);
        return res;
    }
    if (!std::filesystem::exists(dll_path)) {
        res.error = "Missing x86 core DLL: " + wide_to_utf8(dll_path);
        return res;
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength        = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        res.error = "CreatePipe failed";
        return res;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb         = sizeof(si);
    si.dwFlags    = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError  = write_pipe;

    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + helper_path + L"\" \"" + exe_path + L"\" \"" + dll_path + L"\" \"" + mods_dir + L"\"";
    if (!extra_args.empty()) {
        cmd += L" \"" + extra_args + L"\"";
    }

    BOOL ok = CreateProcessW(
        helper_path.c_str(),
        cmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        nullptr,
        &si,
        &pi);
    CloseHandle(write_pipe);

    if (!ok) {
        CloseHandle(read_pipe);
        res.error = "Failed to spawn gmml_inject_x86.exe (err=" + std::to_string(GetLastError()) + ")";
        return res;
    }

    std::string output;
    char buf[512];
    DWORD got = 0;
    while (ReadFile(read_pipe, buf, sizeof(buf) - 1, &got, nullptr) && got > 0) {
        buf[got] = '\0';
        output += buf;
    }
    CloseHandle(read_pipe);

    WaitForSingleObject(pi.hProcess, 10000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exit_code != 0) {
        res.error = "gmml_inject_x86.exe failed (code=" + std::to_string(exit_code) + "): " + output;
        return res;
    }

    auto pos = output.find("PID=");
    if (pos == std::string::npos) {
        res.error = "Helper did not report PID: " + output;
        return res;
    }
    res.pid = static_cast<uint32_t>(std::strtoul(output.c_str() + pos + 4, nullptr, 10));
    res.ok  = (res.pid != 0);
    return res;
}

struct ScopedEnvVar {
    std::wstring name;
    bool         had_prev = false;
    std::wstring prev;

    ScopedEnvVar(const wchar_t* var_name, const std::wstring& value) : name(var_name) {
        if (const DWORD needed = GetEnvironmentVariableW(var_name, nullptr, 0); needed > 0) {
            prev.resize(needed, L'\0');
            const DWORD copied = GetEnvironmentVariableW(var_name, prev.data(), needed);
            prev.resize(copied);
            had_prev = true;
        }
        SetEnvironmentVariableW(var_name, value.c_str());
    }

    ~ScopedEnvVar() {
        SetEnvironmentVariableW(name.c_str(), had_prev ? prev.c_str() : nullptr);
    }
};

} // namespace

LaunchResult launch_and_inject_game(const std::wstring& exe_path,
                                    const std::wstring& bin_dir,
                                    const std::wstring& mods_dir,
                                    const std::wstring& data_dir,
                                    const std::vector<std::string>& enabled_mods,
                                    const std::wstring& extra_args) {
    std::wstring target_exe    = exe_path;
    std::wstring combined_args = extra_args;

    auto info = inspect_pe_file(exe_path);
    if (!info.valid) {
        LaunchResult r;
        r.error = "Not a valid Windows PE executable: " + wide_to_utf8(exe_path);
        return r;
    }

    if (info.is_iexpress_sfx) {
        auto sfx = extract_iexpress_sfx(exe_path);
        if (!sfx.ok) {
            LaunchResult r;
            r.error = sfx.error;
            return r;
        }
        target_exe = sfx.inner_exe_path;
        if (!sfx.inner_args.empty()) {
            combined_args = combined_args.empty()
                                ? sfx.inner_args
                                : (sfx.inner_args + L" " + combined_args);
        }
        info = inspect_pe_file(target_exe);
        if (!info.valid) {
            LaunchResult r;
            r.error = "Extracted GMS1 SFX executable is invalid: " + wide_to_utf8(target_exe);
            return r;
        }
    }

    // Pass per-game enabled mod IDs and data root directory via environment so both
    // x64 direct launch and x86 helper launch inherit the exact configuration.
    const std::wstring enabled_json_w = utf8_to_wide(nlohmann::json(enabled_mods).dump());
    ScopedEnvVar env_enabled(L"GMML_ENABLED_MODS", enabled_json_w);
    ScopedEnvVar env_data(L"GMML_DATA_DIR", data_dir);

    const std::filesystem::path bin(bin_dir);
    if (info.arch == PeArch::X64) {
        return launch_x64_direct(target_exe, (bin / L"gmml_core_x64.dll").wstring(), mods_dir, combined_args);
    }
    return launch_x86_via_helper(
        target_exe,
        (bin / L"gmml_inject_x86.exe").wstring(),
        (bin / L"gmml_core_x86.dll").wstring(),
        mods_dir,
        combined_args);
}

} // namespace gmml
