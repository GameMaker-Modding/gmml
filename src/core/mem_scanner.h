#pragma once

#include "common/pe_utils.h"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace gmml {

class MemScanner {
public:
    explicit MemScanner(void* module_base = nullptr);

    uintptr_t module_base() const { return base_; }
    const std::vector<PeSectionInfo>& sections() const { return sections_; }

    // Find NUL-terminated ASCII string inside module sections.
    std::vector<uintptr_t> find_ascii_string(std::string_view text, bool include_nul = true) const;

    // Find NUL-terminated UTF-16LE string inside module sections.
    std::vector<uintptr_t> find_utf16_string(std::wstring_view text, bool include_nul = true) const;

    // Find executable-section references to target_va:
    //   x86: 4-byte immediate VA
    //   x64: RIP-relative LEA/MOV (48/4C 8D/8B [rip+disp32])
    std::vector<uintptr_t> find_code_xrefs(uintptr_t target_va) const;

    // IDA-style hex pattern scan in executable sections (e.g. "80 3D ?? ?? ?? ?? 00 74 0A E8").
    std::vector<uintptr_t> find_pattern_exec(std::string_view ida_pattern) const;

    // Search a raw byte sequence in executable sections.
    std::vector<uintptr_t> find_bytes_exec(const void* bytes, size_t len) const;

    // Decode x86/x64 relative E8 (CALL rel32) or E9 (JMP rel32) target address.
    static std::optional<uintptr_t> decode_rel32_branch(uintptr_t insn_addr);

    // Search backward from a code address for the nearest function start (CC/90 padding or standard prologue).
    uintptr_t find_function_start_backwards(uintptr_t code_addr, size_t max_back = 256) const;

    // Validate whether an address lies inside any executable section of the target module.
    bool is_in_exec_section(uintptr_t addr) const;
    bool is_in_module(uintptr_t addr) const;

private:
    uintptr_t                  base_ = 0;
    std::vector<PeSectionInfo> sections_;
};

} // namespace gmml
