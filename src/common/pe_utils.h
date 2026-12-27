#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace gmml {

enum class PeArch : uint8_t {
    Unknown = 0,
    X86,
    X64,
};

enum class GMRuntimeKind : uint8_t {
    Unknown = 0,
    GM80,
    GM81_82,
    GMS1_VM,
    GMS1_YYC,
    GMS1_SFX,
    GMS2_VM,
    GMS2_YYC,
};

struct PeSectionInfo {
    std::string name;
    uintptr_t   va = 0;
    size_t      size = 0;
    uint32_t    characteristics = 0;
    bool        executable = false;
    bool        writable = false;
};

struct PeFileInspection {
    bool          valid = false;
    PeArch        arch = PeArch::Unknown;
    GMRuntimeKind detected_kind = GMRuntimeKind::Unknown;
    bool          has_d3d8 = false;
    bool          has_d3d9 = false;
    bool          has_d3d11 = false;
    bool          has_data_win = false;
    bool          is_iexpress_sfx = false;
};

const char* pe_arch_name(PeArch arch);
const char* gm_runtime_kind_name(GMRuntimeKind kind);

// Inspect an executable file on disk (used by launcher before launching).
PeFileInspection inspect_pe_file(const std::wstring& exe_path);

// Enumerate loaded sections of an in-memory module (used by core DLL).
std::vector<PeSectionInfo> get_module_sections(void* module_base);

// Detect the runtime kind of the current host game process in memory.
GMRuntimeKind detect_current_process_runtime();

// Helper to get the directory containing a given module (or current exe if null).
std::wstring get_module_directory(void* module_handle);

} // namespace gmml
