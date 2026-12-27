#include "common/pe_utils.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace gmml {

namespace {

bool mem_contains(const uint8_t* haystack, size_t haystack_len, const void* needle, size_t needle_len) {
    if (!haystack || !needle || needle_len == 0 || haystack_len < needle_len) {
        return false;
    }
    const std::string_view hay(reinterpret_cast<const char*>(haystack), haystack_len);
    const std::string_view ndl(reinterpret_cast<const char*>(needle), needle_len);
    return hay.find(ndl) != std::string_view::npos;
}

bool mem_contains_ascii_ci(const uint8_t* haystack, size_t haystack_len, std::string_view needle) {
    if (!haystack || needle.empty() || haystack_len < needle.size()) {
        return false;
    }
    // Fast case-insensitive ASCII search anchored on the first character (lower/upper).
    const unsigned char first_lo = static_cast<unsigned char>(needle[0] | 0x20);
    const size_t limit = haystack_len - needle.size();
    for (size_t i = 0; i <= limit; ++i) {
        if ((haystack[i] | 0x20u) != first_lo) continue;
        bool match = true;
        for (size_t j = 1; j < needle.size(); ++j) {
            const unsigned char a = haystack[i + j];
            const unsigned char b = static_cast<unsigned char>(needle[j]);
            if (a != b && ((a | 0x20u) != (b | 0x20u) || (b | 0x20u) < 'a' || (b | 0x20u) > 'z')) {
                match = false;
                break;
            }
        }
        if (match) return true;
    }
    return false;
}

// Distinguish true YYC compiled object functions ("gml_Object_<name>...") from the bare
// "gml_Object_" prefix string (or a single leftover YoYo debug string in 2015 GMS1 VM runners).
bool mem_has_yyc_object_symbol(const uint8_t* haystack, size_t haystack_len) {
    const std::string prefix = std::string("gml_") + "Object_";
    if (!haystack || haystack_len <= prefix.size()) return false;

    const std::string_view hay(reinterpret_cast<const char*>(haystack), haystack_len);
    size_t pos = 0;
    int matches = 0;
    while ((pos = hay.find(prefix, pos)) != std::string_view::npos) {
        const size_t after = pos + prefix.size();
        if (after < haystack_len) {
            const unsigned char c = haystack[after];
            if (std::isalnum(c) || c == '_') {
                if (++matches >= 2) {
                    return true;
                }
            }
        }
        ++pos;
    }
    return false;
}

bool module_contains_bytes(void* module_base, const void* needle, size_t needle_len) {
    auto secs = get_module_sections(module_base);
    for (const auto& s : secs) {
        if (s.size == 0) continue;
        // Skip writable BSS-like or huge data only if unreadable; inspect .text/.rdata/.itext/.data
        if (s.name == ".rsrc" || s.name == ".reloc") continue;
        if (mem_contains(reinterpret_cast<const uint8_t*>(s.va), s.size, needle, needle_len)) {
            return true;
        }
    }
    return false;
}

bool module_has_yyc_object_symbol(void* module_base) {
    auto secs = get_module_sections(module_base);
    for (const auto& s : secs) {
        if (s.size == 0) continue;
        if (s.name == ".rsrc" || s.name == ".reloc") continue;
        if (mem_has_yyc_object_symbol(reinterpret_cast<const uint8_t*>(s.va), s.size)) {
            return true;
        }
    }
    return false;
}

// Inspect Microsoft IExpress (wextract) RT_RCDATA "CABINET" header without decompressing
// to detect GMS1 Single-Executable packages (which bundle data.win + inner runner .exe).
bool probe_iexpress_gms_sfx(const std::wstring& exe_path) {
    HMODULE hmod = LoadLibraryExW(
        exe_path.c_str(), nullptr,
        LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!hmod) return false;

    bool is_gms_sfx = false;
    HRSRC hcab = FindResourceW(hmod, L"CABINET", MAKEINTRESOURCEW(10));
    HRSRC hrun = FindResourceW(hmod, L"RUNPROGRAM", MAKEINTRESOURCEW(10));
    if (hcab && hrun) {
        const DWORD cab_sz = SizeofResource(hmod, hcab);
        HGLOBAL hgl = LoadResource(hmod, hcab);
        const auto* data = hgl ? static_cast<const uint8_t*>(LockResource(hgl)) : nullptr;
        if (data && cab_sz >= 36 && std::memcmp(data, "MSCF", 4) == 0) {
            uint32_t off_files = 0;
            uint16_t num_files = 0;
            std::memcpy(&off_files, data + 16, sizeof(off_files));
            std::memcpy(&num_files, data + 28, sizeof(num_files));

            bool has_data_win = false;
            bool has_inner_exe = false;
            size_t pos = off_files;
            for (uint16_t i = 0; i < num_files && pos + 16 < cab_sz; ++i) {
                pos += 16; // skip CFFILE fixed header
                const size_t name_start = pos;
                while (pos < cab_sz && data[pos] != 0 && (pos - name_start) < 512) {
                    ++pos;
                }
                if (pos >= cab_sz || data[pos] != 0) break;

                std::string fname(reinterpret_cast<const char*>(data + name_start), pos - name_start);
                ++pos; // skip NUL

                // Extract basename and lowercase ASCII
                const size_t slash = fname.find_last_of("\\/");
                if (slash != std::string::npos) {
                    fname = fname.substr(slash + 1);
                }
                for (char& c : fname) {
                    if (static_cast<unsigned char>(c) < 128) {
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    }
                }

                if (fname == "data.win") {
                    has_data_win = true;
                } else if (fname.size() > 4 && fname.compare(fname.size() - 4, 4, ".exe") == 0) {
                    has_inner_exe = true;
                }
                if (has_data_win && has_inner_exe) {
                    is_gms_sfx = true;
                    break;
                }
            }
        }
    }

    FreeLibrary(hmod);
    return is_gms_sfx;
}

bool has_imported_dll(void* module_base, const char* target_dll_lower) {
    if (!module_base) return false;
    auto* base = static_cast<const uint8_t*>(module_base);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return false;

    auto* imp = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; imp->Name != 0; ++imp) {
        const char* name = reinterpret_cast<const char*>(base + imp->Name);
        std::string lower(name);
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower.find(target_dll_lower) != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

const char* pe_arch_name(PeArch arch) {
    switch (arch) {
        case PeArch::X86: return "x86";
        case PeArch::X64: return "x64";
        default:          return "unknown";
    }
}

const char* gm_runtime_kind_name(GMRuntimeKind kind) {
    switch (kind) {
        case GMRuntimeKind::GM80:     return "GM8.0";
        case GMRuntimeKind::GM81_82:  return "GM8.1/8.2";
        case GMRuntimeKind::GMS1_VM:  return "GMS1 (VM)";
        case GMRuntimeKind::GMS1_YYC: return "GMS1 (YYC)";
        case GMRuntimeKind::GMS1_SFX: return "GMS1 (Single EXE)";
        case GMRuntimeKind::GMS2_VM:  return "GMS2 (VM)";
        case GMRuntimeKind::GMS2_YYC: return "GMS2 (YYC)";
        default:                      return "Unknown";
    }
}

PeFileInspection inspect_pe_file(const std::wstring& exe_path) {
    PeFileInspection res;
    std::ifstream f(exe_path, std::ios::binary);
    if (!f) return res;

    f.seekg(0, std::ios::end);
    const auto end_pos = f.tellg();
    if (end_pos <= 0) return res;
    const auto file_size = static_cast<size_t>(end_pos);
    f.seekg(0, std::ios::beg);
    if (file_size < sizeof(IMAGE_DOS_HEADER) + 256) return res;

    // Fast PE header validation before reading section payloads.
    const size_t hdr_read = std::min<size_t>(file_size, 4096);
    std::vector<uint8_t> hdr(hdr_read);
    f.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr_read));
    if (!f) return res;

    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(hdr.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return res;
    if (dos->e_lfanew < 0 || static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_FILE_HEADER) + 24 > hdr.size()) {
        return res;
    }

    const uint32_t sig = *reinterpret_cast<const uint32_t*>(hdr.data() + dos->e_lfanew);
    if (sig != IMAGE_NT_SIGNATURE) return res;

    auto* fh = reinterpret_cast<const IMAGE_FILE_HEADER*>(hdr.data() + dos->e_lfanew + 4);
    if (fh->Machine == IMAGE_FILE_MACHINE_I386) {
        res.arch = PeArch::X86;
    } else if (fh->Machine == IMAGE_FILE_MACHINE_AMD64) {
        res.arch = PeArch::X64;
    } else {
        return res;
    }
    res.valid = true;

    // Bound read to the end of PE sections (skips huge appended GM8 asset overlays).
    // For huge YYC / virtual-box executables (> 24 MB), selectively read data/import sections
    // first (.rdata, .data, .idata, etc.) so strings past a 20+ MB .text are never truncated.
    size_t pe_extent = file_size;
    std::vector<IMAGE_SECTION_HEADER> sections;
    const size_t sec_off = static_cast<size_t>(dos->e_lfanew) + 4 + sizeof(IMAGE_FILE_HEADER) + fh->SizeOfOptionalHeader;
    const size_t sec_end = sec_off + static_cast<size_t>(fh->NumberOfSections) * sizeof(IMAGE_SECTION_HEADER);
    if (fh->NumberOfSections > 0 && sec_end <= hdr.size()) {
        size_t max_raw_end = 0;
        const auto* sec = reinterpret_cast<const IMAGE_SECTION_HEADER*>(hdr.data() + sec_off);
        sections.assign(sec, sec + fh->NumberOfSections);
        for (const auto& s : sections) {
            const size_t raw_end = static_cast<size_t>(s.PointerToRawData) + static_cast<size_t>(s.SizeOfRawData);
            if (raw_end > max_raw_end) max_raw_end = raw_end;
        }
        if (max_raw_end > 0 && max_raw_end < pe_extent) {
            pe_extent = max_raw_end;
        }
    }

    constexpr size_t kMaxScanBudget = 24 * 1024 * 1024;
    std::vector<uint8_t> buf;
    if (pe_extent <= kMaxScanBudget || sections.empty()) {
        const size_t read_size = std::min<size_t>(pe_extent, kMaxScanBudget);
        buf.resize(read_size);
        f.seekg(0, std::ios::beg);
        f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(read_size));
    } else {
        buf.reserve(kMaxScanBudget);
        auto append_section = [&](const IMAGE_SECTION_HEADER& s) {
            if (s.SizeOfRawData == 0 || s.PointerToRawData >= file_size || buf.size() >= kMaxScanBudget) return;
            const size_t avail = std::min<size_t>(s.SizeOfRawData, file_size - s.PointerToRawData);
            const size_t take  = std::min<size_t>(avail, kMaxScanBudget - buf.size());
            if (take == 0) return;
            const size_t old_sz = buf.size();
            buf.resize(old_sz + take);
            f.seekg(static_cast<std::streamoff>(s.PointerToRawData), std::ios::beg);
            f.read(reinterpret_cast<char*>(buf.data() + old_sz), static_cast<std::streamsize>(take));
        };
        auto sec_name_is_skip = [](const IMAGE_SECTION_HEADER& s) {
            char n[9] = {};
            std::memcpy(n, s.Name, 8);
            std::string_view sv(n);
            return sv == ".rsrc" || sv == ".reloc" || sv == ".pdata" || sv.rfind(".enigma", 0) == 0;
        };
        // Pass 1: non-executable data/rdata/import sections (always contain GML strings, imports, and YYC names).
        for (const auto& s : sections) {
            if (sec_name_is_skip(s)) continue;
            if ((s.Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0) {
                append_section(s);
            }
        }
        // Pass 2: fill any remaining budget from executable sections (for Delphi/GM8 inline strings).
        for (const auto& s : sections) {
            if (sec_name_is_skip(s)) continue;
            if ((s.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0) {
                append_section(s);
            }
        }
    }

    // Assemble GML runner marker probes dynamically so gmml_launcher.exe never matches itself.
    // Check the primary marker first to short-circuit non-GameMaker executables in 1-2 SIMD passes.
    const std::string m_show_dbg_a = std::string("show_debug_") + "message";
    const std::wstring m_show_dbg_w = std::wstring(L"show_debug_") + L"message";

    bool has_gm_ascii = false;
    if (mem_contains(buf.data(), buf.size(), m_show_dbg_a.data(), m_show_dbg_a.size())) {
        const std::string m_room_go_a  = std::string("room_") + "goto";
        const std::string m_draw_spr_a = std::string("draw_") + "sprite";
        has_gm_ascii =
            mem_contains(buf.data(), buf.size(), m_room_go_a.data(), m_room_go_a.size()) &&
            mem_contains(buf.data(), buf.size(), m_draw_spr_a.data(), m_draw_spr_a.size());
    }

    bool has_gm_wide = false;
    if (!has_gm_ascii && res.arch == PeArch::X86 &&
        mem_contains(buf.data(), buf.size(), m_show_dbg_w.data(), m_show_dbg_w.size() * sizeof(wchar_t))) {
        const std::wstring m_room_go_w  = std::wstring(L"room_") + L"goto";
        const std::wstring m_draw_spr_w = std::wstring(L"draw_") + L"sprite";
        has_gm_wide =
            mem_contains(buf.data(), buf.size(), m_room_go_w.data(), m_room_go_w.size() * sizeof(wchar_t)) &&
            mem_contains(buf.data(), buf.size(), m_draw_spr_w.data(), m_draw_spr_w.size() * sizeof(wchar_t));
    }

    if (!has_gm_ascii && !has_gm_wide) {
        // Check for GMS1 Single-Executable IExpress (wextract) wrapper bundling CABINET + RUNPROGRAM.
        const size_t stub_scan = std::min<size_t>(buf.size(), 128 * 1024);
        const std::string m_cab = std::string("CAB") + "INET";
        const std::string m_run = std::string("RUN") + "PROGRAM";
        if (mem_contains(buf.data(), stub_scan, m_cab.data(), m_cab.size()) &&
            mem_contains(buf.data(), stub_scan, m_run.data(), m_run.size()) &&
            probe_iexpress_gms_sfx(exe_path)) {
            res.is_iexpress_sfx = true;
            res.has_data_win    = true;
            res.detected_kind   = GMRuntimeKind::GMS1_SFX;
        }
        return res;
    }

    res.has_d3d8  = mem_contains_ascii_ci(buf.data(), buf.size(), "d3d8.dll");
    res.has_d3d9  = mem_contains_ascii_ci(buf.data(), buf.size(), "d3d9.dll") ||
                    mem_contains_ascii_ci(buf.data(), buf.size(), "d3dx9_");
    res.has_d3d11 = mem_contains_ascii_ci(buf.data(), buf.size(), "d3d11.dll");

    if (res.has_d3d8 && res.arch == PeArch::X86) {
        if (has_gm_wide) {
            res.detected_kind = GMRuntimeKind::GM81_82;
        } else if (has_gm_ascii) {
            res.detected_kind = GMRuntimeKind::GM80;
        }
    } else if (has_gm_ascii) {
        const bool is_yyc = mem_has_yyc_object_symbol(buf.data(), buf.size());
        if (res.has_d3d11 || res.arch == PeArch::X64) {
            res.detected_kind = is_yyc ? GMRuntimeKind::GMS2_YYC : GMRuntimeKind::GMS2_VM;
        } else {
            if (!res.has_d3d9) {
                std::filesystem::path p(exe_path);
                std::error_code ec;
                res.has_data_win = std::filesystem::exists(p.parent_path() / L"data.win", ec);
            }
            if (res.has_d3d9 || res.has_data_win) {
                res.detected_kind = is_yyc ? GMRuntimeKind::GMS1_YYC : GMRuntimeKind::GMS1_VM;
            }
        }
    }

    return res;
}

std::vector<PeSectionInfo> get_module_sections(void* module_base) {
    std::vector<PeSectionInfo> out;
    if (!module_base) return out;

    auto* base = static_cast<uint8_t*>(module_base);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return out;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return out;

    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        char name_buf[9] = {};
        std::memcpy(name_buf, sec->Name, 8);

        PeSectionInfo info;
        info.name = name_buf;
        info.va = reinterpret_cast<uintptr_t>(base + sec->VirtualAddress);
        info.size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        info.characteristics = sec->Characteristics;
        info.executable = (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
        info.writable = (sec->Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
        out.push_back(std::move(info));
    }
    return out;
}

GMRuntimeKind detect_current_process_runtime() {
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return GMRuntimeKind::Unknown;

#ifdef _WIN64
    const bool is_yyc = module_has_yyc_object_symbol(exe);
    return is_yyc ? GMRuntimeKind::GMS2_YYC : GMRuntimeKind::GMS2_VM;
#else
    if (has_imported_dll(exe, "d3d8.dll")) {
        const std::wstring probe_w = std::wstring(L"show_debug_") + L"message";
        if (module_contains_bytes(exe, probe_w.data(), probe_w.size() * sizeof(wchar_t))) {
            return GMRuntimeKind::GM81_82;
        }
        return GMRuntimeKind::GM80;
    }

    const bool is_d3d11 = has_imported_dll(exe, "d3d11.dll");
    const bool is_yyc = module_has_yyc_object_symbol(exe);
    if (is_d3d11) {
        return is_yyc ? GMRuntimeKind::GMS2_YYC : GMRuntimeKind::GMS2_VM;
    }
    return is_yyc ? GMRuntimeKind::GMS1_YYC : GMRuntimeKind::GMS1_VM;
#endif
}

std::wstring get_module_directory(void* module_handle) {
    wchar_t buf[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(static_cast<HMODULE>(module_handle), buf, MAX_PATH);
    if (len == 0) return {};
    std::filesystem::path p(buf);
    return p.parent_path().wstring();
}

} // namespace gmml
