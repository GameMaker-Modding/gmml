#include "core/mem_scanner.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace gmml {

namespace {

struct PatternByte {
    uint8_t value = 0;
    bool    wildcard = false;
};

std::vector<PatternByte> parse_ida_pattern(std::string_view pat) {
    std::vector<PatternByte> out;
    size_t i = 0;
    while (i < pat.size()) {
        while (i < pat.size() && (pat[i] == ' ' || pat[i] == '\t')) ++i;
        if (i >= pat.size()) break;
        if (pat[i] == '?') {
            out.push_back(PatternByte{0, true});
            while (i < pat.size() && pat[i] == '?') ++i;
        } else {
            auto hex_val = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            int hi = hex_val(pat[i]);
            int lo = (i + 1 < pat.size()) ? hex_val(pat[i + 1]) : -1;
            if (hi >= 0 && lo >= 0) {
                out.push_back(PatternByte{static_cast<uint8_t>((hi << 4) | lo), false});
                i += 2;
            } else {
                ++i;
            }
        }
    }
    return out;
}

} // namespace

MemScanner::MemScanner(void* module_base) {
    void* mod = module_base ? module_base : static_cast<void*>(GetModuleHandleW(nullptr));
    base_ = reinterpret_cast<uintptr_t>(mod);
    sections_ = get_module_sections(mod);
}

std::vector<uintptr_t> MemScanner::find_ascii_string(std::string_view text, bool include_nul) const {
    std::vector<uintptr_t> results;
    if (text.empty()) return results;

    std::string needle(text);
    if (include_nul) needle.push_back('\0');
    const auto* n_begin = reinterpret_cast<const uint8_t*>(needle.data());
    const auto* n_end   = n_begin + needle.size();

    for (const auto& sec : sections_) {
        if (sec.size < needle.size()) continue;
        if (sec.name == ".rsrc" || sec.name == ".reloc") continue;
        const auto* begin = reinterpret_cast<const uint8_t*>(sec.va);
        const auto* end   = begin + sec.size;
        const auto* cur   = begin;
        while (cur < end) {
            const auto* hit = std::search(cur, end, n_begin, n_end);
            if (hit == end) break;
            results.push_back(reinterpret_cast<uintptr_t>(hit));
            cur = hit + 1;
        }
    }
    return results;
}

std::vector<uintptr_t> MemScanner::find_utf16_string(std::wstring_view text, bool include_nul) const {
    std::vector<uintptr_t> results;
    if (text.empty()) return results;

    std::wstring needle(text);
    if (include_nul) needle.push_back(L'\0');
    const auto* n_begin = reinterpret_cast<const uint8_t*>(needle.data());
    const auto* n_end   = n_begin + needle.size() * sizeof(wchar_t);
    const size_t n_bytes = static_cast<size_t>(n_end - n_begin);

    for (const auto& sec : sections_) {
        if (sec.size < n_bytes) continue;
        if (sec.name == ".rsrc" || sec.name == ".reloc") continue;
        const auto* begin = reinterpret_cast<const uint8_t*>(sec.va);
        const auto* end   = begin + sec.size;
        const auto* cur   = begin;
        while (cur < end) {
            const auto* hit = std::search(cur, end, n_begin, n_end);
            if (hit == end) break;
            results.push_back(reinterpret_cast<uintptr_t>(hit));
            cur = hit + 2;
        }
    }
    return results;
}

std::vector<uintptr_t> MemScanner::find_code_xrefs(uintptr_t target_va) const {
    std::vector<uintptr_t> results;

    for (const auto& sec : sections_) {
        if (!sec.executable || sec.size < 8) continue;
        const auto* data = reinterpret_cast<const uint8_t*>(sec.va);
#ifdef _WIN64
        for (size_t i = 0; i + 7 <= sec.size; ++i) {
            const uint8_t b0 = data[i];
            const uint8_t b1 = data[i + 1];
            const uint8_t b2 = data[i + 2];
            // REX.W (48/4C) + LEA (8D) or MOV (8B), ModRM mod=00 rm=101 (RIP-relative)
            if ((b0 == 0x48 || b0 == 0x4C) && (b1 == 0x8D || b1 == 0x8B) && ((b2 & 0xC7) == 0x05)) {
                int32_t disp = 0;
                std::memcpy(&disp, data + i + 3, sizeof(disp));
                const uintptr_t rip = sec.va + i + 7;
                if (rip + static_cast<intptr_t>(disp) == target_va) {
                    results.push_back(sec.va + i);
                }
            }
        }
#else
        const uint32_t needle32 = static_cast<uint32_t>(target_va);
        const auto* n_begin = reinterpret_cast<const uint8_t*>(&needle32);
        const auto* n_end   = n_begin + sizeof(needle32);
        const auto* end     = data + sec.size;
        const auto* cur     = data;
        while (cur < end) {
            const auto* hit = std::search(cur, end, n_begin, n_end);
            if (hit == end) break;
            results.push_back(reinterpret_cast<uintptr_t>(hit));
            cur = hit + 1;
        }
#endif
    }
    return results;
}

std::vector<uintptr_t> MemScanner::find_pattern_exec(std::string_view ida_pattern) const {
    std::vector<uintptr_t> results;
    const auto pat = parse_ida_pattern(ida_pattern);
    if (pat.empty()) return results;

    for (const auto& sec : sections_) {
        if (!sec.executable || sec.size < pat.size()) continue;
        const auto* data = reinterpret_cast<const uint8_t*>(sec.va);
        const size_t limit = sec.size - pat.size();
        for (size_t i = 0; i <= limit; ++i) {
            bool match = true;
            for (size_t j = 0; j < pat.size(); ++j) {
                if (!pat[j].wildcard && data[i + j] != pat[j].value) {
                    match = false;
                    break;
                }
            }
            if (match) {
                results.push_back(sec.va + i);
            }
        }
    }
    return results;
}

std::vector<uintptr_t> MemScanner::find_bytes_exec(const void* bytes, size_t len) const {
    std::vector<uintptr_t> results;
    if (!bytes || len == 0) return results;
    const auto* n_begin = static_cast<const uint8_t*>(bytes);
    const auto* n_end   = n_begin + len;

    for (const auto& sec : sections_) {
        if (!sec.executable || sec.size < len) continue;
        const auto* begin = reinterpret_cast<const uint8_t*>(sec.va);
        const auto* end   = begin + sec.size;
        const auto* cur   = begin;
        while (cur < end) {
            const auto* hit = std::search(cur, end, n_begin, n_end);
            if (hit == end) break;
            results.push_back(reinterpret_cast<uintptr_t>(hit));
            cur = hit + 1;
        }
    }
    return results;
}

std::optional<uintptr_t> MemScanner::decode_rel32_branch(uintptr_t insn_addr) {
    if (!insn_addr) return std::nullopt;
    const auto* p = reinterpret_cast<const uint8_t*>(insn_addr);
    if (p[0] != 0xE8 && p[0] != 0xE9) {
        return std::nullopt;
    }
    int32_t rel = 0;
    std::memcpy(&rel, p + 1, sizeof(rel));
    return insn_addr + 5 + static_cast<intptr_t>(rel);
}

uintptr_t MemScanner::find_function_start_backwards(uintptr_t code_addr, size_t max_back) const {
    if (!is_in_exec_section(code_addr)) return 0;

    // Look for alignment padding (CC / 90) or RET + CC preceding a function entry.
    for (size_t back = 1; back <= max_back; ++back) {
        const uintptr_t p = code_addr - back;
        if (!is_in_exec_section(p) || !is_in_exec_section(p - 4)) break;
        const auto* b = reinterpret_cast<const uint8_t*>(p);

        if (b[0] == 0xCC || b[0] == 0x90) continue;

        // INT3 padding immediately before a function entry (either >=2 CC bytes, or 1 CC byte on a 16-byte boundary / after RET).
        if (b[-1] == 0xCC && (b[-2] == 0xCC || b[-2] == 0xC3 || (p & 0xF) == 0)) {
            return p;
        }
        // Classic x86 Delphi / MSVC frame prologue right after RET or NOP/INT3
        if ((b[-1] == 0xC3 || b[-1] == 0xCC || b[-1] == 0x90) && b[0] == 0x55 && b[1] == 0x8B && b[2] == 0xEC) {
            return p;
        }
    }
    return 0;
}

bool MemScanner::is_in_exec_section(uintptr_t addr) const {
    for (const auto& sec : sections_) {
        if (sec.executable && addr >= sec.va && addr < sec.va + sec.size) {
            return true;
        }
    }
    return false;
}

bool MemScanner::is_in_module(uintptr_t addr) const {
    for (const auto& sec : sections_) {
        if (addr >= sec.va && addr < sec.va + sec.size) {
            return true;
        }
    }
    return false;
}

} // namespace gmml
