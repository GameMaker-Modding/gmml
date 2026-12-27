#include "core/backend_gms/gms_resolver.h"

#include "common/log.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace gmml {

namespace {

#ifdef _WIN64
struct X64FuncRange {
    uintptr_t begin = 0;
    uintptr_t end   = 0;
};

// Resolve the true function start/end for any x64 instruction address by following
// Win64 UNW_FLAG_CHAININFO chained .pdata unwind entries (handles MSVC shrink-wrapping).
X64FuncRange resolve_x64_function_range(uintptr_t pc) {
    DWORD64 img_base = 0;
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(static_cast<DWORD64>(pc), &img_base, nullptr);
    if (!rf) return {};

    for (int depth = 0; depth < 8 && rf; ++depth) {
        const auto* uw = reinterpret_cast<const uint8_t*>(img_base + rf->UnwindData);
        const uint8_t flags = uw[0] >> 3;
        if ((flags & UNW_FLAG_CHAININFO) == 0) {
            break;
        }
        const uint8_t count_of_codes = uw[2];
        const size_t aligned_codes = (static_cast<size_t>(count_of_codes) + 1u) & ~size_t{1};
        // Chained RUNTIME_FUNCTION sits immediately after the aligned UNWIND_CODE array (header is 4 bytes, each code 2 bytes).
        rf = reinterpret_cast<PRUNTIME_FUNCTION>(const_cast<uint8_t*>(uw + 4 + aligned_codes * 2));
    }
    if (!rf) return {};
    return X64FuncRange{
        static_cast<uintptr_t>(img_base + rf->BeginAddress),
        static_cast<uintptr_t>(img_base + rf->EndAddress),
    };
}

uintptr_t resolve_x64_function_entry(uintptr_t pc) {
    return resolve_x64_function_range(pc).begin;
}

// Extract the_functions, the_numb, and RFunction stride (24 or 80) from a non-inlined x64 Function_Add.
void extract_x64_function_table_from_fn(const MemScanner& scanner, uintptr_t fn_va, GmsResolvedAddresses& out) {
    if (!fn_va || !scanner.is_in_exec_section(fn_va + 0xA0)) return;
    const auto* f = reinterpret_cast<const uint8_t*>(fn_va);

    size_t stride = 0;
    uintptr_t found_numb  = 0;
    uintptr_t found_funcs = 0;
    size_t inc_pos = 0;

    for (size_t i = 0; i + 7 <= 0xB8 && scanner.is_in_exec_section(fn_va + i + 7); ++i) {
        // Stride detection:
        //   80 bytes: `48 8D ?? 80` (lea r64, [rax+rax*4]) followed closely by `48 C1 E? 04` (shl r64, 4)
        //   24 bytes: `48 8D ?? 40/49` (lea r64, [r+r*2]) followed closely by `48 C1 E? 03` (shl r64, 3)
        if (!stride && f[i] == 0x48 && f[i + 1] == 0x8D && i + 8 <= 0xB8) {
            if (f[i + 3] == 0x80 && f[i + 4] == 0x48 && f[i + 5] == 0xC1 &&
                (f[i + 6] & 0xF8) == 0xE0 && f[i + 7] == 0x04) {
                stride = 80;
            } else if ((f[i + 3] == 0x40 || f[i + 3] == 0x49) &&
                       f[i + 4] == 0x48 && f[i + 5] == 0xC1 &&
                       (f[i + 6] & 0xF8) == 0xE0 && f[i + 7] == 0x03) {
                stride = 24;
            }
        }

        // `FF C0..C7` (inc reg32) marks the `++the_numb` update (distinct from `add the_max, 500`).
        if (!inc_pos && f[i] == 0xFF && (f[i + 1] & 0xF8) == 0xC0) {
            // Confirm a store `89 <mod=00,rm=101> <disp32>` to `the_numb` appears within 16 bytes after `inc`.
            for (size_t k = i + 2; k + 6 <= i + 20 && k + 6 <= 0xB8; ++k) {
                if (f[k] == 0x89 && (f[k + 1] & 0xC7) == 0x05) {
                    int32_t disp = 0;
                    std::memcpy(&disp, f + k + 2, sizeof(disp));
                    uintptr_t tgt = (fn_va + k + 6) + static_cast<intptr_t>(disp);
                    if (scanner.is_in_module(tgt)) {
                        found_numb = tgt;
                        inc_pos    = k + 6;
                        break;
                    }
                }
            }
        }
    }

    // Locate `the_functions` pointer loaded via `48 8B <mod=00,rm=101> <disp32>` right after `++the_numb`
    // (or in the entry-write tail of Function_Add).
    if (found_numb && inc_pos > 0) {
        for (size_t i = inc_pos; i + 7 <= 0xD0 && scanner.is_in_exec_section(fn_va + i + 7); ++i) {
            if ((f[i] == 0x48 || f[i] == 0x4C) && f[i + 1] == 0x8B && (f[i + 2] & 0xC7) == 0x05) {
                int32_t disp = 0;
                std::memcpy(&disp, f + i + 3, sizeof(disp));
                uintptr_t tgt = (fn_va + i + 7) + static_cast<intptr_t>(disp);
                if (scanner.is_in_module(tgt) && tgt != found_numb) {
                    found_funcs = tgt;
                    break;
                }
            }
        }
    }

    if (found_numb && found_funcs && (stride == 24 || stride == 80)) {
        out.the_numb_addr          = found_numb;
        out.the_functions_ptr_addr = found_funcs;
        out.rfunction_stride       = stride;
    }
}

uintptr_t find_x64_free_rvalue_in_vge(const MemScanner& scanner, uintptr_t vge_fn) {
    if (!vge_fn || !scanner.is_in_exec_section(vge_fn + 0x100)) return 0;
    const auto* b = reinterpret_cast<const uint8_t*>(vge_fn);
    for (size_t k = 0; k + 15 <= 0x160 && scanner.is_in_exec_section(vge_fn + k + 15); ++k) {
        if (b[k] == 0xF6 && b[k + 1] == 0xC2 && b[k + 2] == 0x46 &&
            b[k + 3] == 0x74 && b[k + 5] == 0x48 && b[k + 6] == 0x8D &&
            b[k + 10] == 0xE8) {
            auto free_fn = MemScanner::decode_rel32_branch(vge_fn + k + 10);
            if (free_fn && scanner.is_in_exec_section(*free_fn)) {
                return *free_fn;
            }
        }
    }
    return 0;
}
#endif

// Find Draw_Room and DoAStep via the cross-version GraphicsPerf::Push(0xFF00FFFF, "Draw")
// followed by `cmp byte ptr [Draw_Automatic], 0; jz +10; call Draw_Room`.
void resolve_step_and_draw(const MemScanner& scanner, GmsResolvedAddresses& out) {
    // Pattern: 80 3D ?? ?? ?? ?? 00 74 0A E8 ?? ?? ?? ??
    // On x86: `cmp byte ptr ds:[abs32], 0; je +10; call rel32`
    // On x64: `cmp byte ptr [rip+rel32], 0; je +10; call rel32`
    // Both have the exact same 14-byte machine encoding!
    const auto matches = scanner.find_pattern_exec("80 3D ?? ?? ?? ?? 00 74 0A E8 ?? ?? ?? ??");
    const uint32_t draw_color_imm = 0xFF00FFFFu;
#ifdef _WIN64
    std::vector<uintptr_t> draw_caller_fns;
#else
    uintptr_t draw_room_callsite = 0;
#endif

    for (uintptr_t hit : matches) {
        // Confirm GraphicsPerf::Push(0xFF00FFFF, ...) appears within 64 bytes before `hit`.
        bool near_draw_color = false;
        const size_t lookback = 64;
        if (scanner.is_in_exec_section(hit - lookback)) {
            const auto* window = reinterpret_cast<const uint8_t*>(hit - lookback);
            for (size_t i = 0; i + 4 <= lookback; ++i) {
                uint32_t v = 0;
                std::memcpy(&v, window + i, sizeof(v));
                if (v == draw_color_imm) {
                    near_draw_color = true;
                    break;
                }
            }
        }
        if (!near_draw_color) continue;

        auto draw_room = MemScanner::decode_rel32_branch(hit + 9);
        if (draw_room && scanner.is_in_exec_section(*draw_room)) {
            if (!out.draw_room) {
                out.draw_room = *draw_room;
#ifndef _WIN64
                draw_room_callsite = hit;
#endif
            }
#ifdef _WIN64
            if (uintptr_t fn = resolve_x64_function_entry(hit)) {
                draw_caller_fns.push_back(fn);
            }
#else
            break;
#endif
        }
    }

#ifdef _WIN64
    // Resolve true DoAStep on x64 across all GMS2 eras (2022..2026 VM & YYC):
    //   - Modern 2024+ runners may emit a dead/uncalled duplicate of DoADraw before the live one,
    //     or split DoADraw out of DoAStep.
    //   - True DoAStep ALWAYS references "Garbage Collector" and either directly contains the
    //     Draw_Room callsite (DoADraw inlined) or directly calls a DoADraw function in draw_caller_fns.
    if (!draw_caller_fns.empty()) {
        auto is_draw_caller = [&](uintptr_t fn) {
            for (uintptr_t dc : draw_caller_fns) {
                if (dc == fn) return true;
            }
            return false;
        };

        auto gc_strs = scanner.find_ascii_string("Garbage Collector", true);
        uintptr_t direct_match = 0;
        uintptr_t caller_match = 0;
        for (uintptr_t str_va : gc_strs) {
            auto xrefs = scanner.find_code_xrefs(str_va);
            for (uintptr_t xref : xrefs) {
                const auto range = resolve_x64_function_range(xref);
                if (!range.begin) continue;
                if (is_draw_caller(range.begin)) {
                    direct_match = range.begin;
                    break;
                }
                if (!caller_match && range.end > range.begin) {
                    const size_t scan_len = std::min<size_t>(range.end - range.begin, 0x400);
                    const auto* code = reinterpret_cast<const uint8_t*>(range.begin);
                    for (size_t i = 0; i + 5 <= scan_len && scanner.is_in_exec_section(range.begin + i + 5); ++i) {
                        if (code[i] == 0xE8) {
                            auto tgt = MemScanner::decode_rel32_branch(range.begin + i);
                            if (tgt && is_draw_caller(*tgt)) {
                                caller_match = range.begin;
                                break;
                            }
                        }
                    }
                }
            }
            if (direct_match) break;
        }

        if (direct_match) {
            out.do_a_step = direct_match;
        } else if (caller_match) {
            out.do_a_step = caller_match;
        } else {
            out.do_a_step = draw_caller_fns.front();
        }
    }
#endif

    // Locate DrawTheRoom(YYRECT* r) for world-space per-view rendering hooks.
#ifdef _WIN64
    if (out.draw_room && scanner.is_in_exec_section(out.draw_room + 0x1200)) {
        std::unordered_map<uintptr_t, int> target_counts;
        const auto* dr = reinterpret_cast<const uint8_t*>(out.draw_room);
        for (size_t i = 0; i + 5 <= 0x1200; ++i) {
            if (dr[i] == 0xE8) {
                auto tgt = MemScanner::decode_rel32_branch(out.draw_room + i);
                if (tgt && *tgt < out.draw_room && (out.draw_room - *tgt) <= 0x2000 &&
                    scanner.is_in_exec_section(*tgt)) {
                    if (++target_counts[*tgt] >= 2) {
                        out.draw_the_room = *tgt;
                        break;
                    }
                }
            }
        }
    }
#else
    // x86 GMS1 / GMS2: DrawTheRoom uniquely contains `push 0x48 (ev_draw_begin); push 8 (EVENT_DRAW)`.
    {
        auto begin_hits = scanner.find_pattern_exec("6A 48 6A 08");
        for (uintptr_t h : begin_hits) {
            uintptr_t fn = scanner.find_function_start_backwards(h, 256);
            if (!fn) {
                // GMS1 DrawTheRoom can immediately follow a switch jump table with no INT3 padding;
                // fall back to matching its MSVC x86 SEH prologue `6A FF 68 <handler> 64 A1 00 00 00 00`.
                for (size_t back = 16; back <= 256; ++back) {
                    const uintptr_t p = h - back;
                    if (!scanner.is_in_exec_section(p) || !scanner.is_in_exec_section(p + 13)) break;
                    const auto* b = reinterpret_cast<const uint8_t*>(p);
                    if (b[0] == 0x6A && b[1] == 0xFF && b[2] == 0x68 &&
                        b[7] == 0x64 && b[8] == 0xA1 && b[9] == 0x00 && b[10] == 0x00 &&
                        b[11] == 0x00 && b[12] == 0x00) {
                        if (scanner.is_in_exec_section(p - 3) &&
                            b[-3] == 0x55 && b[-2] == 0x8B && b[-1] == 0xEC) {
                            fn = p - 3;
                        } else {
                            fn = p;
                        }
                        break;
                    }
                }
            }
            if (fn) {
                out.draw_the_room = fn;
                break;
            }
        }
    }
#endif

    // Resolve DoAStep via "Garbage Collector" string xref if not already found (primary path on x86).
    if (!out.do_a_step) {
        auto gc_strs = scanner.find_ascii_string("Garbage Collector", true);
        for (uintptr_t str_va : gc_strs) {
            auto xrefs = scanner.find_code_xrefs(str_va);
            for (uintptr_t xref : xrefs) {
#ifdef _WIN64
                if (uintptr_t fn = resolve_x64_function_entry(xref)) {
                    out.do_a_step = fn;
                    break;
                }
#else
                uintptr_t fn = scanner.find_function_start_backwards(xref, 96);
                if (fn) {
                    out.do_a_step = fn;
                    break;
                }
#endif
            }
            if (out.do_a_step) break;
        }
    }

#ifndef _WIN64
    // Fallback for older GMS1 runners (e.g. 2015 GMS 1.4.1567) that predate the "Garbage Collector"
    // profiler marker: walk backwards from the Draw_Room call site inside DoAStep to its MSVC prologue.
    if (!out.do_a_step && draw_room_callsite) {
        for (size_t back = 16; back <= 2048; ++back) {
            const uintptr_t p = draw_room_callsite - back;
            if (!scanner.is_in_exec_section(p - 2) || !scanner.is_in_exec_section(p + 3)) break;
            const auto* b = reinterpret_cast<const uint8_t*>(p);
            if (b[-2] == 0xCC && b[-1] == 0xCC &&
                b[0] == 0x55 && b[1] == 0x8B && b[2] == 0xEC) {
                out.do_a_step = p;
                break;
            }
        }
    }
#endif
}

void resolve_function_table(const MemScanner& scanner, GmsResolvedAddresses& out) {
    const char* probes[] = {"show_debug_message", "variable_instance_get", "draw_text"};

    for (const char* probe : probes) {
        auto str_vas = scanner.find_ascii_string(probe, true);
        for (uintptr_t str_va : str_vas) {
            auto xrefs = scanner.find_code_xrefs(str_va);
            for (uintptr_t xref : xrefs) {
#ifdef _WIN64
                // Case 1 (modern GMS2 x64): Function_Add is inlined.
                // Pattern around `lea rax, [rip + str_va]` (7 bytes):
                //   Preceding ~40 bytes: `44 89 05 <disp32>` or `89 05 <disp32>` writing `the_numb`
                //   Following ~32 bytes: `48 8B 05 <disp32>` loading `the_functions`
                const auto* code = reinterpret_cast<const uint8_t*>(xref);
                uintptr_t found_funcs = 0;
                uintptr_t found_numb  = 0;

                // Scan forward up to 40 bytes for `48 8B 05 <disp32>` (mov rax, [rip + the_functions])
                // or `E8 <rel32>` (non-inlined Function_Add).
                for (size_t off = 7; off < 40; ++off) {
                    if (!scanner.is_in_exec_section(xref + off + 7)) break;
                    if (code[off] == 0x48 && code[off + 1] == 0x8B && (code[off + 2] & 0xC7) == 0x05) {
                        int32_t disp = 0;
                        std::memcpy(&disp, code + off + 3, sizeof(disp));
                        uintptr_t target = (xref + off + 7) + static_cast<intptr_t>(disp);
                        if (scanner.is_in_module(target)) {
                            found_funcs = target;
                            break;
                        }
                    }
                    if (code[off] == 0xE8 && off < 20) {
                        auto callee = MemScanner::decode_rel32_branch(xref + off);
                        if (callee && scanner.is_in_exec_section(*callee)) {
                            out.function_add = *callee;
                            extract_x64_function_table_from_fn(scanner, *callee, out);
                            return;
                        }
                    }
                }

                // Scan backward up to 48 bytes for `44 89 05 <disp32>` or `89 05 <disp32>` (store to the_numb).
                if (found_funcs && scanner.is_in_exec_section(xref - 48)) {
                    const auto* prev = reinterpret_cast<const uint8_t*>(xref - 48);
                    for (size_t i = 48; i >= 7; --i) {
                        const size_t idx = i - 7;
                        if ((prev[idx] == 0x44 || prev[idx] == 0x41) && prev[idx + 1] == 0x89 && (prev[idx + 2] & 0xC7) == 0x05) {
                            int32_t disp = 0;
                            std::memcpy(&disp, prev + idx + 3, sizeof(disp));
                            uintptr_t target = (xref - 48 + idx + 7) + static_cast<intptr_t>(disp);
                            if (scanner.is_in_module(target) && target != found_funcs) {
                                found_numb = target;
                                break;
                            }
                        } else if (prev[idx] == 0x89 && (prev[idx + 1] & 0xC7) == 0x05) {
                            int32_t disp = 0;
                            std::memcpy(&disp, prev + idx + 2, sizeof(disp));
                            uintptr_t target = (xref - 48 + idx + 6) + static_cast<intptr_t>(disp);
                            if (scanner.is_in_module(target) && target != found_funcs) {
                                found_numb = target;
                                break;
                            }
                        }
                    }
                }

                if (found_funcs && found_numb) {
                    out.the_functions_ptr_addr = found_funcs;
                    out.the_numb_addr          = found_numb;
                    out.rfunction_stride       = 24;
                    return;
                }
#else
                // x86 GMS1 / GMS2:
                //   6A 00                push regonly
                //   6A xx                push argnumb
                //   68 <routine>         push routine
                //   68 <str_va>          push str_va   <-- xref points at <str_va> (xref-1 == 0x68)
                //   E8 <rel32>           call Function_Add
                if (scanner.is_in_exec_section(xref - 1) && scanner.is_in_exec_section(xref + 9)) {
                    const auto* p = reinterpret_cast<const uint8_t*>(xref);
                    if (p[-1] == 0x68 && p[4] == 0xE8) {
                        auto fn = MemScanner::decode_rel32_branch(xref + 4);
                        if (fn && scanner.is_in_exec_section(*fn)) {
                            out.function_add = *fn;
                            return;
                        }
                    }
                }
#endif
            }
        }
    }
}

void resolve_perform_event(const MemScanner& scanner, GmsResolvedAddresses& out) {
    auto strs = scanner.find_ascii_string("PerformEvent recursion", false);
    for (uintptr_t str_va : strs) {
        auto xrefs = scanner.find_code_xrefs(str_va);
        for (uintptr_t xref : xrefs) {
#ifdef _WIN64
            if (uintptr_t fn = resolve_x64_function_entry(xref)) {
                out.perform_event_object = fn;
                return;
            }
#else
            uintptr_t fn = scanner.find_function_start_backwards(xref, 256);
            if (fn) {
                out.perform_event_object = fn;
                return;
            }
#endif
        }
    }
}

void resolve_rvalue_free_and_builtin_vars(const MemScanner& scanner, GmsResolvedAddresses& out) {
#ifdef _WIN64
    // 1. Resolve GMS2 x64 builtin_variables[500] and builtin_numb via "fps_real" -> Variable_BuiltIn_Add.
    const char* var_probes[] = {"fps_real", "current_time"};
    for (const char* vp : var_probes) {
        auto str_vas = scanner.find_ascii_string(vp, true);
        for (uintptr_t str_va : str_vas) {
            auto xrefs = scanner.find_code_xrefs(str_va);
            for (uintptr_t xref : xrefs) {
                if (!scanner.is_in_exec_section(xref + 16)) continue;
                const auto* code = reinterpret_cast<const uint8_t*>(xref);
                // `lea rcx, [rip + "fps_real"]` (7 bytes) immediately followed by `E8 <Variable_BuiltIn_Add>`
                if (code[7] == 0xE8) {
                    auto vba = MemScanner::decode_rel32_branch(xref + 7);
                    if (!vba || !scanner.is_in_exec_section(*vba + 0x60)) continue;
                    const auto* f = reinterpret_cast<const uint8_t*>(*vba);
                    uintptr_t found_numb = 0;
                    uintptr_t found_arr  = 0;
                    bool saw_shl5 = false;
                    for (size_t i = 0; i + 7 <= 0x80; ++i) {
                        // `48/4C 63 05/0D/... <disp32>` -> movsxd <reg>, dword ptr [rip + builtin_numb]
                        if (!found_numb && (f[i] == 0x48 || f[i] == 0x4C) &&
                            f[i + 1] == 0x63 && (f[i + 2] & 0xC7) == 0x05) {
                            int32_t disp = 0;
                            std::memcpy(&disp, f + i + 3, sizeof(disp));
                            uintptr_t tgt = (*vba + i + 7) + static_cast<intptr_t>(disp);
                            if (scanner.is_in_module(tgt)) found_numb = tgt;
                        }
                        // `48 C1 E? 05` -> shl <reg>, 5 (index * sizeof(RVarRoutine64) == 32)
                        if (f[i] == 0x48 && f[i + 1] == 0xC1 && (f[i + 2] & 0xF8) == 0xE0 && f[i + 3] == 0x05) {
                            saw_shl5 = true;
                        }
                        // `4C 8D 25 <disp32>` (or 48/4C 8D [rip+disp]) immediately following `shl <reg>, 5`
                        if (!found_arr && saw_shl5 && (f[i] == 0x4C || f[i] == 0x48) &&
                            f[i + 1] == 0x8D && (f[i + 2] & 0xC7) == 0x05) {
                            int32_t disp = 0;
                            std::memcpy(&disp, f + i + 3, sizeof(disp));
                            uintptr_t tgt = (*vba + i + 7) + static_cast<intptr_t>(disp);
                            if (scanner.is_in_module(tgt) && tgt != found_numb) found_arr = tgt;
                        }
                    }
                    if (found_numb && found_arr) {
                        out.builtin_vars_numb_addr  = found_numb;
                        out.builtin_vars_array_addr = found_arr;
                        break;
                    }
                }
            }
            if (out.builtin_vars_array_addr) break;
        }
        if (out.builtin_vars_array_addr) break;
    }

    // 2. Resolve GMS2 x64 FREE_RValue__Pre(GmsRValue*) inside F_VariableGlobalExists:
    //    `F6 C2 46 74 ?? 48 8D ?? ?? ?? E8 <rel32>`.
    //    Scan both before (non-inlined Function_Add: `lea rdx, [fn]; lea rcx, [str]; call`)
    //    and after (inlined Function_Add: `lea rax, [str]; ... lea r9, [fn]`) the string xref.
    auto vge_strs = scanner.find_ascii_string("variable_global_exists", true);
    for (uintptr_t str_va : vge_strs) {
        auto xrefs = scanner.find_code_xrefs(str_va);
        for (uintptr_t xref : xrefs) {
            const uintptr_t win_start = (xref >= 24 && scanner.is_in_exec_section(xref - 24)) ? (xref - 24) : xref;
            const uintptr_t win_end   = xref + 28;
            if (!scanner.is_in_exec_section(win_end + 7)) continue;
            for (uintptr_t p = win_start; p < win_end; ++p) {
                if (p == xref) continue;
                const auto* reg = reinterpret_cast<const uint8_t*>(p);
                if ((reg[0] == 0x48 || reg[0] == 0x4C) && reg[1] == 0x8D && (reg[2] & 0xC7) == 0x05) {
                    int32_t disp = 0;
                    std::memcpy(&disp, reg + 3, sizeof(disp));
                    uintptr_t fn = (p + 7) + static_cast<intptr_t>(disp);
                    if (uintptr_t free_fn = find_x64_free_rvalue_in_vge(scanner, fn)) {
                        out.free_rvalue_pre = free_fn;
                        return;
                    }
                }
            }
        }
    }
#else
    // 1. x86 GMS1 & GMS2: resolve builtin_variables[500] (16-byte stride) and builtin_numb
    //    via "fps_real" / "current_time" -> Variable_BuiltIn_Add:
    //      mov reg, ds:[builtin_numb]   (A1 <addr> or 8B <mod=00,rm=101> <addr>)
    //      cmp reg, 500                 (3D F4 01 00 00 or 81 F8..FF F4 01 00 00)
    //      ...
    //      shl reg, 4                   (C1 E0..E7 04)
    //      lea reg, [reg + builtin_variables]  (8D <mod=10> <addr>)
    const char* var_probes[] = {"fps_real", "current_time"};
    for (const char* vp : var_probes) {
        auto str_vas = scanner.find_ascii_string(vp, true);
        for (uintptr_t str_va : str_vas) {
            auto xrefs = scanner.find_code_xrefs(str_va);
            for (uintptr_t xref : xrefs) {
                if (!scanner.is_in_exec_section(xref - 1) || !scanner.is_in_exec_section(xref + 9)) continue;
                const auto* p = reinterpret_cast<const uint8_t*>(xref);
                if (p[-1] != 0x68 || p[4] != 0xE8) continue;
                auto vba = MemScanner::decode_rel32_branch(xref + 4);
                if (!vba || !scanner.is_in_exec_section(*vba + 0x40)) continue;

                const auto* f = reinterpret_cast<const uint8_t*>(*vba);
                uintptr_t found_numb = 0;
                uintptr_t found_arr  = 0;
                bool saw_shl4 = false;
                for (size_t i = 0; i + 12 <= 0x48; ++i) {
                    if (!found_numb) {
                        if (f[i] == 0xA1 &&
                            f[i + 5] == 0x3D && f[i + 6] == 0xF4 && f[i + 7] == 0x01 &&
                            f[i + 8] == 0x00 && f[i + 9] == 0x00) {
                            uint32_t addr = 0;
                            std::memcpy(&addr, f + i + 1, sizeof(addr));
                            if (scanner.is_in_module(addr)) found_numb = addr;
                        } else if (f[i] == 0x8B && (f[i + 1] & 0xC7) == 0x05 &&
                                   f[i + 6] == 0x81 && (f[i + 7] & 0xF8) == 0xF8 &&
                                   f[i + 8] == 0xF4 && f[i + 9] == 0x01 &&
                                   f[i + 10] == 0x00 && f[i + 11] == 0x00) {
                            uint32_t addr = 0;
                            std::memcpy(&addr, f + i + 2, sizeof(addr));
                            if (scanner.is_in_module(addr)) found_numb = addr;
                        }
                    }
                    if (f[i] == 0xC1 && (f[i + 1] & 0xF8) == 0xE0 && f[i + 2] == 0x04) {
                        saw_shl4 = true;
                    }
                    if (!found_arr && saw_shl4 && f[i] == 0x8D && (f[i + 1] & 0xC0) == 0x80 &&
                        (f[i + 1] & 0x07) != 0x04) {
                        uint32_t addr = 0;
                        std::memcpy(&addr, f + i + 2, sizeof(addr));
                        if (scanner.is_in_module(addr) && addr != found_numb) found_arr = addr;
                    }
                }
                if (found_numb && found_arr) {
                    out.builtin_vars_numb_addr  = found_numb;
                    out.builtin_vars_array_addr = found_arr;
                    break;
                }
            }
            if (out.builtin_vars_array_addr) break;
        }
        if (out.builtin_vars_array_addr) break;
    }

    // Helper: find registered built-in C++ routine address from its Function_Add push xref.
    auto find_x86_builtin_fn = [&](const char* sym) -> uintptr_t {
        auto strs = scanner.find_ascii_string(sym, true);
        for (uintptr_t sva : strs) {
            auto xrefs = scanner.find_code_xrefs(sva);
            for (uintptr_t xref : xrefs) {
                if (!scanner.is_in_exec_section(xref - 6) || !scanner.is_in_exec_section(xref + 9)) continue;
                const auto* p = reinterpret_cast<const uint8_t*>(xref);
                if (p[-1] == 0x68 && p[-6] == 0x68 && p[4] == 0xE8) {
                    uint32_t fn_va = 0;
                    std::memcpy(&fn_va, p - 5, sizeof(fn_va));
                    if (scanner.is_in_exec_section(fn_va)) return fn_va;
                }
            }
        }
        return 0;
    };

    // 2. x86 GMS1 & GMS2: resolve FREE_RValue__Pre / RefString cleanup & raw-string ABI from F_VariableGlobalExists.
    if (uintptr_t vge_fn = find_x86_builtin_fn("variable_global_exists");
        vge_fn && scanner.is_in_exec_section(vge_fn + 0x140)) {
        const auto* body = reinterpret_cast<const uint8_t*>(vge_fn);
        bool found_free = false;
        for (size_t i = 0; i + 24 <= 0x120 && !found_free; ++i) {
            const bool is_mask_fc = (body[i] == 0xFC && body[i + 1] == 0xFF && body[i + 2] == 0xFF && body[i + 3] == 0x00);
            const bool is_mask_ff = (body[i] == 0x25 && body[i + 1] == 0xFF && body[i + 2] == 0xFF && body[i + 3] == 0xFF && body[i + 4] == 0x00);
            if (!is_mask_fc && !is_mask_ff) continue;

            // Find `sub eax/ecx, 1` (`83 E8/E9 01`) followed within 16 bytes by `je <str_blk>` (`0F 84 rel32`).
            for (size_t j = i + 4; j + 9 <= i + 36 && !found_free; ++j) {
                if (body[j] != 0x83 || (body[j + 1] != 0xE8 && body[j + 1] != 0xE9) || body[j + 2] != 0x01) {
                    continue;
                }
                for (size_t k = j + 3; k + 6 <= j + 18 && !found_free; ++k) {
                    if (body[k] != 0x0F || body[k + 1] != 0x84) continue;
                    int32_t rel = 0;
                    std::memcpy(&rel, body + k + 2, sizeof(rel));
                    const uintptr_t str_blk = (vge_fn + k + 6) + static_cast<intptr_t>(rel);
                    if (!scanner.is_in_exec_section(str_blk + 0x20)) continue;

                    // Also check the VALUE_ARRAY cleanup loop right after `je str_blk` for
                    // `push esi; call FREE_RValue__Pre; ... add esi, 10h` (2015 & 2016 GMS1).
                    for (size_t q = k + 6; q + 16 <= k + 0x160 && scanner.is_in_exec_section(vge_fn + q + 16); ++q) {
                        if (body[q] == 0x56 && body[q + 1] == 0xE8) {
                            bool has_add_esi_10 = false;
                            for (size_t r = q + 6; r + 3 <= q + 36 && scanner.is_in_exec_section(vge_fn + r + 3); ++r) {
                                if (body[r] == 0x83 && body[r + 1] == 0xC6 && body[r + 2] == 0x10) {
                                    has_add_esi_10 = true;
                                    break;
                                }
                            }
                            if (has_add_esi_10) {
                                auto free_pre = MemScanner::decode_rel32_branch(vge_fn + q + 1);
                                if (free_pre && scanner.is_in_exec_section(*free_pre)) {
                                    out.free_rvalue_pre = *free_pre;
                                    break;
                                }
                            }
                        }
                    }

                    // Collect direct E8 calls inside the VALUE_STRING cleanup block up to `ret` (0xC3).
                    std::vector<uintptr_t> calls;
                    const auto* sb = reinterpret_cast<const uint8_t*>(str_blk);
                    for (size_t m = 0; m + 5 <= 0x50 && scanner.is_in_exec_section(str_blk + m + 5); ++m) {
                        if (sb[m] == 0xC3) break;
                        if (sb[m] == 0xE8) {
                            auto tgt = MemScanner::decode_rel32_branch(str_blk + m);
                            if (tgt && scanner.is_in_exec_section(*tgt)) {
                                calls.push_back(*tgt);
                                m += 4;
                            }
                        }
                    }

                    if (calls.size() == 5) {
                        // 2018 GMS1 x86: [0]=LOCK, [1]=YYFree, [2]=unlink(thiscall), [3]=op_delete, [4]=UNLOCK
                        out.rvalue_lock_mutex   = calls[0];
                        out.yy_free             = calls[1];
                        out.refstring_unlink    = calls[2];
                        out.op_delete           = calls[3];
                        out.rvalue_unlock_mutex = calls[4];
                        found_free = true;
                    } else if (calls.size() == 1) {
                        // Either RefString::remove (2016 GMS1 / GMS2 x86) or direct YYFree(char*) (2015 GMS1).
                        // Scan up to 0x50 bytes to clear MSVC SEH prologues before `add [reg+4], -1` / `dec [reg+4]`.
                        bool decrements_refcount = false;
                        if (scanner.is_in_exec_section(calls[0] + 0x50)) {
                            const auto* cf = reinterpret_cast<const uint8_t*>(calls[0]);
                            for (size_t u = 0; u + 4 <= 0x50; ++u) {
                                if ((cf[u] == 0x83 && (cf[u + 1] & 0xF8) == 0x40 && cf[u + 2] == 0x04 && cf[u + 3] == 0xFF) ||
                                    (cf[u] == 0xFF && (cf[u + 1] & 0xF8) == 0x48 && cf[u + 2] == 0x04)) {
                                    decrements_refcount = true;
                                    break;
                                }
                            }
                        }
                        if (decrements_refcount || !scanner.find_ascii_string("variable_instance_get_names", true).empty()) {
                            out.refstring_remove = calls[0];
                        } else {
                            out.yy_free            = calls[0];
                            out.raw_string_rvalues = true;
                        }
                        found_free = true;
                    } else if (out.free_rvalue_pre) {
                        found_free = true;
                    }
                }
            }
        }
    }

    // Cross-check raw string ABI on F_VariableGlobalGet (2015 GMS1 dereferences args[0] directly via `8B 08 51 E8`).
    if (!out.raw_string_rvalues) {
        if (uintptr_t vgg_fn = find_x86_builtin_fn("variable_global_get");
            vgg_fn && scanner.is_in_exec_section(vgg_fn + 16)) {
            const auto* b = reinterpret_cast<const uint8_t*>(vgg_fn);
            for (size_t i = 0; i + 4 <= 12; ++i) {
                if (b[i] == 0x8B && b[i + 1] == 0x08 && b[i + 2] == 0x51 && b[i + 3] == 0xE8) {
                    out.raw_string_rvalues = true;
                    break;
                }
            }
        }
    }

    // 3. x86 GMS1 draw-state globals (polyfill for missing draw_get_font / draw_get_halign / draw_get_valign).
    auto resolve_gms1_draw_global = [&](const char* set_fn_name, uint32_t expected_imm) -> uintptr_t {
        uintptr_t fn_va = find_x86_builtin_fn(set_fn_name);
        if (!fn_va || !scanner.is_in_exec_section(fn_va + 0x20)) return 0;

        // Take the LAST direct call before INT32 padding (GR_Text_Set_*), supporting both 2016/2018
        // (calls YYGetInt32 first) and 2015 (inlines SSE rounding, which contains 0xC3 in ModRM bytes).
        const auto* body = reinterpret_cast<const uint8_t*>(fn_va);
        uintptr_t inner = 0;
        for (size_t i = 0; i + 5 <= 0x80 && scanner.is_in_exec_section(fn_va + i + 5); ++i) {
            if (body[i] == 0xCC && body[i + 1] == 0xCC) break;
            if (body[i] == 0xE8) {
                auto tgt = MemScanner::decode_rel32_branch(fn_va + i);
                if (tgt && scanner.is_in_exec_section(*tgt)) {
                    inner = *tgt;
                    i += 4;
                }
            }
        }
        if (!inner || !scanner.is_in_exec_section(inner + 0x40)) return 0;
        const auto* ib = reinterpret_cast<const uint8_t*>(inner);
        for (size_t k = 0; k + 10 <= 0x50 && scanner.is_in_exec_section(inner + k + 10); ++k) {
            if (ib[k] == 0xC7 && ib[k + 1] == 0x05) {
                uint32_t addr = 0, imm = 0;
                std::memcpy(&addr, ib + k + 2, sizeof(addr));
                std::memcpy(&imm,  ib + k + 6, sizeof(imm));
                if (imm == expected_imm && scanner.is_in_module(addr)) {
                    return addr;
                }
            }
        }
        return 0;
    };
    if (scanner.find_ascii_string("draw_get_font", true).empty()) {
        out.draw_font_addr   = resolve_gms1_draw_global("draw_set_font",   0xFFFFFFFFu);
        out.draw_halign_addr = resolve_gms1_draw_global("draw_set_halign", 1u);
        out.draw_valign_addr = resolve_gms1_draw_global("draw_set_valign", 1u);
    }

    // 4. Pre-1.4.1772 GMS1 direct variable access & custom variable enumeration (when variable_instance_get_names is absent):
    //    Resolve FindAlloc_Slot, Variable_Global_Get/Set, Variable_Instance_Get/Set, g_pGlobal, g_var_names, and m_yyvarsMap.
    if (scanner.find_ascii_string("variable_instance_get_names", true).empty()) {
        auto collect_direct_calls = [&](uintptr_t fn_va, size_t max_bytes) {
            std::vector<uintptr_t> calls;
            if (!fn_va || !scanner.is_in_exec_section(fn_va + 8)) return calls;
            const auto* b = reinterpret_cast<const uint8_t*>(fn_va);
            for (size_t i = 0; i + 5 <= max_bytes && scanner.is_in_exec_section(fn_va + i + 5); ++i) {
                if (b[i] == 0xCC && b[i + 1] == 0xCC) break;
                if (b[i] == 0xE8) {
                    auto tgt = MemScanner::decode_rel32_branch(fn_va + i);
                    if (tgt && scanner.is_in_exec_section(*tgt)) {
                        calls.push_back(*tgt);
                        i += 4;
                    }
                }
            }
            return calls;
        };

        auto vlg_calls = collect_direct_calls(find_x86_builtin_fn("variable_local_get"), 0x38);
        auto vls_calls = collect_direct_calls(find_x86_builtin_fn("variable_local_set"), 0x38);
        auto vgg_calls = collect_direct_calls(find_x86_builtin_fn("variable_global_get"), 0x38);
        auto vgs_calls = collect_direct_calls(find_x86_builtin_fn("variable_global_set"), 0x38);

        if (vls_calls.size() >= 2) out.var_instance_set = vls_calls.back();
        if (vgg_calls.size() >= 2) out.var_global_get   = vgg_calls.back();
        if (vgs_calls.size() >= 2) out.var_global_set   = vgs_calls.back();

        // Extract g_pGlobal / g_pGlobalMap pointer address from Variable_Global_Get (`8B 0D <addr>`).
        if (out.var_global_get && scanner.is_in_exec_section(out.var_global_get + 0x20)) {
            const auto* gb = reinterpret_cast<const uint8_t*>(out.var_global_get);
            for (size_t i = 0; i + 6 <= 0x20; ++i) {
                if (gb[i] == 0x8B && (gb[i + 1] & 0xC7) == 0x05) {
                    uint32_t addr = 0;
                    std::memcpy(&addr, gb + i + 2, sizeof(addr));
                    if (scanner.is_in_module(addr)) {
                        out.legacy_global_ptr_addr = addr;
                        break;
                    }
                }
            }
        }

        if (vlg_calls.size() >= 2) {
            const uintptr_t find_alloc_fn = vlg_calls[vlg_calls.size() - 2];
            const uintptr_t var_inst_get  = vlg_calls[vlg_calls.size() - 1];
            out.var_find_alloc_slot = find_alloc_fn;
            out.var_instance_get    = var_inst_get;

            // Scan +/- 0x60 bytes around FindAlloc_Slot for Code_Variable_Name:
            //   cmp eax, ds:[count_addr] (3B 05 <count>) ... mov ecx, ds:[arr_addr] (8B 0D <arr>)
            //   where count_addr == arr_addr + 4.
            const uintptr_t scan_start = (find_alloc_fn > 0x60) ? (find_alloc_fn - 0x60) : find_alloc_fn;
            const uintptr_t scan_end   = find_alloc_fn + 0x70;
            for (uintptr_t p = scan_start; p + 18 <= scan_end; ++p) {
                if (!scanner.is_in_exec_section(p) || !scanner.is_in_exec_section(p + 18)) continue;
                const auto* b = reinterpret_cast<const uint8_t*>(p);
                if (b[0] == 0x3B && b[1] == 0x05) {
                    uint32_t cnt_addr = 0;
                    std::memcpy(&cnt_addr, b + 2, sizeof(cnt_addr));
                    if (!scanner.is_in_module(cnt_addr)) continue;
                    for (size_t k = 6; k + 6 <= 16; ++k) {
                        if (b[k] == 0x8B && (b[k + 1] & 0xC7) == 0x05) {
                            uint32_t arr_addr = 0;
                            std::memcpy(&arr_addr, b + k + 2, sizeof(arr_addr));
                            if (arr_addr + 4 == cnt_addr && scanner.is_in_module(arr_addr)) {
                                out.var_names_array_addr = arr_addr;
                                out.var_names_count_addr = cnt_addr;
                                break;
                            }
                        }
                    }
                    if (out.var_names_array_addr) break;
                }
            }

            // 2016 GMS1 (1.4.1700..1.4.1763): InitVarTables right after FindAlloc_Slot allocates two
            // compiled variable name tables: [0] global_var_names, [1] inst_var_names via
            //   `68 <arr> E8 <realloc> ... 89 <mod=00,rm=101> <arr+4>`.
            {
                std::vector<uintptr_t> split_tables;
                for (uintptr_t p = find_alloc_fn + 0x10; p + 20 <= find_alloc_fn + 0xA0; ++p) {
                    if (!scanner.is_in_exec_section(p) || !scanner.is_in_exec_section(p + 20)) break;
                    const auto* b = reinterpret_cast<const uint8_t*>(p);
                    if (b[0] == 0x68 && b[5] == 0xE8) {
                        uint32_t arr_addr = 0;
                        std::memcpy(&arr_addr, b + 1, sizeof(arr_addr));
                        if (!scanner.is_in_module(arr_addr)) continue;
                        for (size_t k = 10; k + 6 <= 22 && scanner.is_in_exec_section(p + k + 6); ++k) {
                            if (b[k] == 0x89 && (b[k + 1] & 0xC7) == 0x05) {
                                uint32_t cnt_addr = 0;
                                std::memcpy(&cnt_addr, b + k + 2, sizeof(cnt_addr));
                                if (cnt_addr == arr_addr + 4) {
                                    split_tables.push_back(arr_addr);
                                    break;
                                }
                            }
                        }
                    }
                }
                if (split_tables.size() >= 2) {
                    out.global_var_names_array_addr = split_tables[0];
                    out.global_var_names_count_addr = split_tables[0] + 4;
                    out.inst_var_names_array_addr   = split_tables[1];
                    out.inst_var_names_count_addr   = split_tables[1] + 4;
                }
            }

            // Inspect Variable_Instance_Get to identify the CInstance variable map layout:
            //   2015 GMS1 (kind=1): `8B 89 <disp32>` (`mov ecx, [ecx + 0xC8]`)
            //   2016 GMS1 (kind=2): `83 79 10 00` + `8B 41 18` + call to m_yyvars getter (`83 7E <off> 00`)
            if (scanner.is_in_exec_section(var_inst_get + 0x68)) {
                const auto* ig = reinterpret_cast<const uint8_t*>(var_inst_get);
                bool saw_2016_hdr = false;
                for (size_t i = 0; i + 6 <= 0x68; ++i) {
                    if (ig[i] == 0x8B && ig[i + 1] == 0x89) {
                        int32_t off = 0;
                        std::memcpy(&off, ig + i + 2, sizeof(off));
                        if (off >= 0x40 && off <= 0x200) {
                            out.legacy_inst_map_kind   = 1;
                            out.legacy_inst_map_offset = off;
                            break;
                        }
                    }
                    if (ig[i] == 0x83 && ig[i + 1] == 0x79 && ig[i + 2] == 0x10 && ig[i + 3] == 0x00) {
                        saw_2016_hdr = true;
                    }
                    if (saw_2016_hdr && ig[i] == 0x81 && ig[i + 1] == 0xC2 &&
                        ig[i + 2] == 0x60 && ig[i + 3] == 0x79 && ig[i + 4] == 0xFE && ig[i + 5] == 0xFF) {
                        // Next E8 call is CInstance::FindOrCreateSlot(slot) -> look for `83 7E <off> 00` (+0x34)
                        for (size_t k = i + 6; k + 5 <= i + 16 && k + 5 <= 0x68; ++k) {
                            if (ig[k] == 0xE8) {
                                auto slot_fn = MemScanner::decode_rel32_branch(var_inst_get + k);
                                if (slot_fn && scanner.is_in_exec_section(*slot_fn + 0x30)) {
                                    const auto* sf = reinterpret_cast<const uint8_t*>(*slot_fn);
                                    for (size_t u = 0; u + 4 <= 0x30; ++u) {
                                        if (sf[u] == 0x83 && sf[u + 1] == 0x7E && sf[u + 3] == 0x00 &&
                                            sf[u + 2] >= 0x10 && sf[u + 2] <= 0x80) {
                                            out.legacy_inst_map_kind   = 2;
                                            out.legacy_inst_map_offset = sf[u + 2];
                                            break;
                                        }
                                    }
                                }
                                break;
                            }
                        }
                        if (out.legacy_inst_map_kind) break;
                    }
                }
            }
        }
    }
#endif
}

void resolve_yyc_funcs(const MemScanner& scanner, GmsResolvedAddresses& out) {
    // Check if the binary contains YYC symbols ("gml_Object_" or "gml_Script_").
    auto probe = scanner.find_ascii_string("gml_Object_", false);
    if (probe.empty()) {
        return;
    }

    // Scan data/rdata sections for pointer pairs { const char* pName, void* pFunc } where
    // pName points to a "gml_Object_" / "gml_Script_" / "gml_GlobalScript_" string and pFunc is in .text.
    std::unordered_map<std::string, uintptr_t> seen;
    for (const auto& sec : scanner.sections()) {
        if (sec.executable || sec.name == ".rsrc" || sec.name == ".reloc" || sec.size < sizeof(uintptr_t) * 2) {
            continue;
        }
        const auto* ptrs = reinterpret_cast<const uintptr_t*>(sec.va);
        const size_t count = sec.size / sizeof(uintptr_t);
        for (size_t i = 0; i + 1 < count; ++i) {
            const uintptr_t cand_name = ptrs[i];
            const uintptr_t cand_fn   = ptrs[i + 1];
            if (!scanner.is_in_module(cand_name) || !scanner.is_in_exec_section(cand_fn)) {
                continue;
            }
            const auto* s = reinterpret_cast<const char*>(cand_name);
            if (std::strncmp(s, "gml_Object_", 11) == 0 ||
                std::strncmp(s, "gml_Script_", 11) == 0 ||
                std::strncmp(s, "gml_GlobalScript_", 17) == 0) {
                // Validate printable ASCII length <= 192
                size_t len = 0;
                bool ok = true;
                while (len < 192 && s[len] != '\0') {
                    unsigned char c = static_cast<unsigned char>(s[len]);
                    if (c < 0x20 || c > 0x7E) {
                        ok = false;
                        break;
                    }
                    ++len;
                }
                if (ok && len >= 12 && s[len] == '\0') {
                    seen.emplace(std::string(s, len), cand_fn);
                }
            }
        }
    }

    out.yyc_funcs.reserve(seen.size());
    for (auto& [name, addr] : seen) {
        out.yyc_funcs.push_back(GmsYycFuncEntry{name, addr});
    }
}

} // namespace

GmsResolvedAddresses resolve_gms_addresses(const MemScanner& scanner) {
    GmsResolvedAddresses res;
    resolve_function_table(scanner, res);
    resolve_step_and_draw(scanner, res);
    resolve_perform_event(scanner, res);
    resolve_rvalue_free_and_builtin_vars(scanner, res);
    resolve_yyc_funcs(scanner, res);

    auto hex = [](uintptr_t v) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(v));
        return std::string(buf);
    };

    log_info("GmsResolver",
             "Function_Add=" + hex(res.function_add) +
             " the_functions=" + hex(res.the_functions_ptr_addr) +
             " the_numb=" + hex(res.the_numb_addr) +
             " DoAStep=" + hex(res.do_a_step) +
             " Draw_Room=" + hex(res.draw_room) +
             " DrawTheRoom=" + hex(res.draw_the_room) +
             " PerformEvent=" + hex(res.perform_event_object) +
             " FreeRV=" + hex(res.free_rvalue_pre ? res.free_rvalue_pre : (res.refstring_remove ? res.refstring_remove : res.yy_free)) +
             " RawStr=" + std::string(res.raw_string_rvalues ? "yes" : "no") +
             " BuiltinVars=" + hex(res.builtin_vars_array_addr) +
             " VarNames=" + hex(res.var_names_array_addr) +
             " GlobNames=" + hex(res.global_var_names_array_addr) +
             " InstNames=" + hex(res.inst_var_names_array_addr) +
             " LegacyMap=" + std::to_string(res.legacy_inst_map_kind) +
             " Font=" + hex(res.draw_font_addr) +
             " YYC_Funcs=" + std::to_string(res.yyc_funcs.size()));
    return res;
}

} // namespace gmml
