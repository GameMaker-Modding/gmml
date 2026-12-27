#include "core/backend_gm8/gm8_resolver.h"

#include "common/log.h"

#include <cstdio>
#include <cstring>
#include <optional>
#include <unordered_map>

namespace gmml {

namespace {

struct BuiltinRegSite {
    uintptr_t function_add = 0;
    uintptr_t routine = 0;
};

// Locate a GM8 `Function_Add('name', routine, argc, reg)` call site.
// Delphi pattern verified across GM8.0, GM8.1, and GM8.2:
//   6A 00                  push 0
//   BA <routine>           mov edx, routine
//   B9 <argc>  (or 33 C9)  mov ecx, argc / xor ecx, ecx
//   B8 <str_va>            mov eax, str_va      <-- xref points to <str_va> (p[-1] == 0xB8)
//   E8 <rel32>             call Function_Add
std::optional<BuiltinRegSite> find_builtin_reg_site(const MemScanner& scanner,
                                                    const char* ascii_name,
                                                    const wchar_t* wide_name,
                                                    bool unicode_strings) {
    auto str_vas = unicode_strings
                       ? scanner.find_utf16_string(wide_name, true)
                       : scanner.find_ascii_string(ascii_name, true);

    for (uintptr_t str_va : str_vas) {
        auto xrefs = scanner.find_code_xrefs(str_va);
        for (uintptr_t xref : xrefs) {
            if (!scanner.is_in_exec_section(xref - 12) || !scanner.is_in_exec_section(xref + 9)) {
                continue;
            }
            const auto* p = reinterpret_cast<const uint8_t*>(xref);
            if (p[-1] != 0xB8 || p[4] != 0xE8) {
                continue;
            }
            auto fn_add = MemScanner::decode_rel32_branch(xref + 4);
            if (!fn_add || !scanner.is_in_exec_section(*fn_add)) {
                continue;
            }

            // Look back up to 16 bytes for `BA <imm32>` (mov edx, routine).
            uintptr_t routine = 0;
            for (int back = 3; back <= 14; ++back) {
                if (p[-back] == 0xBA) {
                    uint32_t cand = 0;
                    std::memcpy(&cand, &p[-back + 1], sizeof(cand));
                    if (scanner.is_in_exec_section(cand)) {
                        routine = cand;
                        break;
                    }
                }
            }
            if (routine) {
                return BuiltinRegSite{*fn_add, routine};
            }
        }
    }
    return std::nullopt;
}

// Collect the first N relative `E8` call targets inside a function body.
std::vector<uintptr_t> collect_direct_calls(const MemScanner& scanner, uintptr_t fn_start, size_t max_bytes) {
    std::vector<uintptr_t> calls;
    if (!scanner.is_in_exec_section(fn_start)) return calls;
    const auto* b = reinterpret_cast<const uint8_t*>(fn_start);
    for (size_t i = 0; i + 5 <= max_bytes; ++i) {
        if (!scanner.is_in_exec_section(fn_start + i + 5)) break;
        if (b[i] == 0xE8) {
            auto target = MemScanner::decode_rel32_branch(fn_start + i);
            if (target && scanner.is_in_exec_section(*target)) {
                calls.push_back(*target);
                i += 4;
            }
        } else if (b[i] == 0xC2 && i > 4) {
            // Stop at function epilogue `ret imm16`.
            break;
        }
    }
    return calls;
}

// Walk forward from Variable_GetValue_Direct across Variable_SetValue_Direct to locate
// Variable_GetValue and Variable_SetValue (adjacent functions in Variable_Main.pas).
void resolve_variable_functions(const MemScanner& scanner, Gm8ResolvedAddresses& out) {
    if (!out.f_variable_local_get) return;

    auto calls = collect_direct_calls(scanner, out.f_variable_local_get, 96);
    if (out.unicode_strings) {
        // GM8.1 / GM8.2 F_VariableLocalGet calls:
        //   [0] @UStrAsg
        //   [1] Code_Variable_Find
        //   [2] Variable_GetValue_Direct
        //   [3] @UStrClr
        if (calls.size() >= 3) {
            out.code_variable_find        = calls[1];
            out.variable_get_value_direct = calls[2];
        }
        if (calls.size() >= 4) {
            out.delphi_str_clr = calls[3];
        }
    } else {
        // GM8.0 F_VariableLocalGet calls:
        //   [0] Code_Variable_Find
        //   [1] Variable_GetValue_Direct
        if (calls.size() >= 2) {
            out.code_variable_find        = calls[0];
            out.variable_get_value_direct = calls[1];
        }

        // Resolve GM8.0 @LStrClr from F_RoomGetName's `lea eax, [ebp-4]; call @LStrClr` epilogue:
        //   8D 45 FC E8 <rel32>
        if (out.f_room_get_name && scanner.is_in_exec_section(out.f_room_get_name + 0x60)) {
            const auto* b = reinterpret_cast<const uint8_t*>(out.f_room_get_name);
            for (size_t i = 0; i + 8 <= 0x70; ++i) {
                if (b[i] == 0x8D && b[i + 1] == 0x45 && b[i + 2] == 0xFC && b[i + 3] == 0xE8) {
                    auto clr = MemScanner::decode_rel32_branch(out.f_room_get_name + i + 3);
                    if (clr && scanner.is_in_exec_section(*clr)) {
                        out.delphi_str_clr = *clr;
                        break;
                    }
                }
            }
        }
    }

    // Resolve Variable_SetValue_Direct from F_VariableLocalSet:
    //   GM8.1/8.2 calls: [0] @UStrAsg, [1] Code_Variable_Find, [2] Variable_SetValue_Direct, [3] @UStrClr
    //   GM8.0     calls: [0] Code_Variable_Find, [1] Variable_SetValue_Direct
    if (out.f_variable_local_set) {
        auto set_calls = collect_direct_calls(scanner, out.f_variable_local_set, 96);
        const size_t idx = out.unicode_strings ? 2 : 1;
        if (set_calls.size() > idx) {
            out.variable_set_value_direct = set_calls[idx];
        }
    }

    if (!out.variable_get_value_direct) return;

    // Scan forward within 1200 bytes of Variable_GetValue_Direct for the exact Delphi prologue of
    // Variable_GetValue and Variable_SetValue:
    //   55 8B EC 83 C4 F0 53 56 57 89 4D F4 89 55 F8 89 45 FC C6 45 F3 <00|01> 83 7D FC FD
    const uintptr_t base = out.variable_get_value_direct;
    for (size_t off = 32; off < 1400; ++off) {
        const uintptr_t cur = base + off;
        if (!scanner.is_in_exec_section(cur + 24)) break;
        const auto* p = reinterpret_cast<const uint8_t*>(cur);
        if (p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC &&
            p[3] == 0x83 && p[4] == 0xC4 && p[5] == 0xF0 &&
            p[6] == 0x53 && p[7] == 0x56 && p[8] == 0x57 &&
            p[18] == 0xC6 && p[19] == 0x45 && p[20] == 0xF3 &&
            p[22] == 0x83 && p[23] == 0x7D && p[24] == 0xFC && p[25] == 0xFD) {
            if (p[21] == 0x00 && !out.variable_get_value) {
                out.variable_get_value = cur;
            } else if (p[21] == 0x01 && !out.variable_set_value) {
                out.variable_set_value = cur;
            }
        }
    }

    // Locate Code_Variable_Find_Name(ind: Integer; var Result: string) right after Code_Variable_Find:
    //   53 56 8B F2 8B D8 81 FB A0 86 01 00   (push ebx; push esi; mov esi, edx; mov ebx, eax; cmp ebx, 100000)
    if (out.code_variable_find) {
        for (size_t off = 0x20; off < 0x120; ++off) {
            const uintptr_t cur = out.code_variable_find + off;
            if (!scanner.is_in_exec_section(cur + 12)) break;
            const auto* p = reinterpret_cast<const uint8_t*>(cur);
            if (p[0] == 0x53 && p[1] == 0x56 && p[2] == 0x8B && p[3] == 0xF2 &&
                p[4] == 0x8B && p[5] == 0xD8 && p[6] == 0x81 && p[7] == 0xFB &&
                p[8] == 0xA0 && p[9] == 0x86 && p[10] == 0x01 && p[11] == 0x00) {
                out.code_variable_find_name = cur;
                break;
            }
        }
    }

    // Extract &Run_Room (CRoom**) and CRoom::GetInstance from Variable_GetValue:
    //   A1 <Run_Room_ptr_ptr> 8B 00 8B 70 68  ...  8B D7 E8 <CRoom::GetInstance>
    if (out.variable_get_value && scanner.is_in_exec_section(out.variable_get_value + 0x60)) {
        const auto* vg = reinterpret_cast<const uint8_t*>(out.variable_get_value);
        for (size_t i = 0; i + 10 <= 0x60; ++i) {
            if (!out.run_room_ptr_ptr && vg[i] == 0xA1 &&
                vg[i + 5] == 0x8B && vg[i + 6] == 0x00 &&
                vg[i + 7] == 0x8B && vg[i + 8] == 0x70 && vg[i + 9] == 0x68) {
                uint32_t addr = 0;
                std::memcpy(&addr, vg + i + 1, sizeof(addr));
                if (scanner.is_in_module(addr)) out.run_room_ptr_ptr = addr;
            }
            if (!out.room_get_instance && vg[i] == 0x8B && vg[i + 1] == 0xD7 && vg[i + 2] == 0xE8) {
                auto fn = MemScanner::decode_rel32_branch(out.variable_get_value + i + 2);
                if (fn && scanner.is_in_exec_section(*fn)) out.room_get_instance = *fn;
            }
        }
    }
}

void resolve_draw_and_step(const MemScanner& scanner, Gm8ResolvedAddresses& out) {
    if (!out.f_screen_redraw) return;

    // F_ScreenRedraw:
    //   push ebp; mov ebp, esp
    //   call Draw_Room
    //   call GR_D3D_Finish_Frame
    //   call GR_D3D_Start_Frame
    auto calls = collect_direct_calls(scanner, out.f_screen_redraw, 32);
    if (calls.empty()) return;
    out.draw_room = calls[0];

    // Locate DrawTheRoom(r: TRect): immediately precedes Draw_Room in Room_Draw.pas and is
    // called >= 2 times inside Draw_Room (views branch + non-views branch).
    if (scanner.is_in_exec_section(out.draw_room + 0x300)) {
        std::unordered_map<uintptr_t, int> target_counts;
        const auto* dr = reinterpret_cast<const uint8_t*>(out.draw_room);
        for (size_t i = 0; i + 5 <= 0x300; ++i) {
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

    // Locate Perform_Event_Object from F_EventPerformObject (last direct call in its body).
    if (out.f_event_perform_object) {
        auto ev_calls = collect_direct_calls(scanner, out.f_event_perform_object, 256);
        if (!ev_calls.empty()) {
            out.perform_event_object = ev_calls.back();
        }
    }

    // Inside DoAStep():
    //   mov eax, [&Draw_Automatic]    (A1 xx xx xx xx)
    //   cmp byte ptr [eax], 0         (80 38 00)
    //   jz +5                         (74 05)
    //   call Draw_Room                (E8 rel32)
    for (const auto& sec : scanner.sections()) {
        if (!sec.executable || sec.size < 16) continue;
        const auto* data = reinterpret_cast<const uint8_t*>(sec.va);
        for (size_t i = 5; i + 5 <= sec.size; ++i) {
            if (data[i] == 0xE8 &&
                data[i - 5] == 0x80 && data[i - 4] == 0x38 && data[i - 3] == 0x00 &&
                data[i - 2] == 0x74 && data[i - 1] == 0x05) {
                auto target = MemScanner::decode_rel32_branch(sec.va + i);
                if (target && *target == out.draw_room) {
                    const uintptr_t call_site = sec.va + i;
                    // Walk backward to the exact Delphi DoAStep prologue verified across GM8.0/8.1/8.2:
                    //   53 56 57 55 51              push ebx; push esi; push edi; push ebp; push ecx
                    //   E8 ?? ?? ?? ??              call Help_IsVisible
                    //   84 C0                       test al, al
                    //   0F 85 ?? ?? 00 00           jne exit
                    //   E8 ?? ?? ?? ??              call Splash_IsVisible
                    for (size_t back = 64; back < 1800; ++back) {
                        const uintptr_t p = call_site - back;
                        if (!scanner.is_in_exec_section(p) || !scanner.is_in_exec_section(p + 20)) break;
                        const auto* b = reinterpret_cast<const uint8_t*>(p);
                        if (b[0] == 0x53 && b[1] == 0x56 && b[2] == 0x57 && b[3] == 0x55 && b[4] == 0x51 &&
                            b[5] == 0xE8 && b[10] == 0x84 && b[11] == 0xC0 &&
                            b[12] == 0x0F && b[13] == 0x85 && b[18] == 0xE8) {
                            out.do_a_step = p;
                            return;
                        }
                    }
                }
            }
        }
    }
}

// Extract a global int32 address written by `C7 05 <abs32> <expected_imm32>` inside the
// 2nd direct callee (GR_Text_Set_*) of F_DrawSetFont / F_DrawSetHAlign / F_DrawSetVAlign.
uintptr_t resolve_draw_state_global(const MemScanner& scanner, uintptr_t f_draw_set, uint32_t expected_imm) {
    if (!f_draw_set) return 0;
    auto calls = collect_direct_calls(scanner, f_draw_set, 48);
    if (calls.size() < 2) return 0;
    const uintptr_t inner = calls[1];
    if (!scanner.is_in_exec_section(inner + 0x40)) return 0;

    const auto* b = reinterpret_cast<const uint8_t*>(inner);
    for (size_t i = 0; i + 10 <= 0x48; ++i) {
        if (b[i] == 0xC7 && b[i + 1] == 0x05) {
            uint32_t addr = 0, imm = 0;
            std::memcpy(&addr, b + i + 2, sizeof(addr));
            std::memcpy(&imm,  b + i + 6, sizeof(imm));
            if (imm == expected_imm && scanner.is_in_module(addr)) {
                return addr;
            }
        }
    }
    return 0;
}

} // namespace

Gm8ResolvedAddresses resolve_gm8_addresses(const MemScanner& scanner, bool unicode_strings) {
    Gm8ResolvedAddresses res;
    res.unicode_strings = unicode_strings;

    if (auto s = find_builtin_reg_site(scanner, "show_debug_message", L"show_debug_message", unicode_strings)) {
        res.function_add = s->function_add;
    }
    if (auto s = find_builtin_reg_site(scanner, "variable_global_get", L"variable_global_get", unicode_strings)) {
        if (!res.function_add) res.function_add = s->function_add;
        res.f_variable_global_get = s->routine;
    }
    if (auto s = find_builtin_reg_site(scanner, "variable_local_get", L"variable_local_get", unicode_strings)) {
        if (!res.function_add) res.function_add = s->function_add;
        res.f_variable_local_get = s->routine;
    }
    if (auto s = find_builtin_reg_site(scanner, "variable_local_set", L"variable_local_set", unicode_strings)) {
        if (!res.function_add) res.function_add = s->function_add;
        res.f_variable_local_set = s->routine;
    }
    if (auto s = find_builtin_reg_site(scanner, "screen_redraw", L"screen_redraw", unicode_strings)) {
        if (!res.function_add) res.function_add = s->function_add;
        res.f_screen_redraw = s->routine;
    }
    if (auto s = find_builtin_reg_site(scanner, "room_get_name", L"room_get_name", unicode_strings)) {
        if (!res.function_add) res.function_add = s->function_add;
        res.f_room_get_name = s->routine;
    }
    if (auto s = find_builtin_reg_site(scanner, "event_perform_object", L"event_perform_object", unicode_strings)) {
        if (!res.function_add) res.function_add = s->function_add;
        res.f_event_perform_object = s->routine;
    }
    if (auto s = find_builtin_reg_site(scanner, "draw_set_font", L"draw_set_font", unicode_strings)) {
        res.draw_font_addr = resolve_draw_state_global(scanner, s->routine, 0xFFFFFFFFu);
    }
    if (auto s = find_builtin_reg_site(scanner, "draw_set_halign", L"draw_set_halign", unicode_strings)) {
        res.draw_halign_addr = resolve_draw_state_global(scanner, s->routine, 1u);
    }
    if (auto s = find_builtin_reg_site(scanner, "draw_set_valign", L"draw_set_valign", unicode_strings)) {
        res.draw_valign_addr = resolve_draw_state_global(scanner, s->routine, 1u);
    }

    resolve_variable_functions(scanner, res);
    resolve_draw_and_step(scanner, res);

    auto hex = [](uintptr_t v) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "0x%X", static_cast<unsigned int>(v));
        return std::string(buf);
    };

    log_info("Gm8Resolver",
             "Unicode=" + std::string(unicode_strings ? "yes" : "no") +
             " Function_Add=" + hex(res.function_add) +
             " CodeVarFind=" + hex(res.code_variable_find) +
             " VarName=" + hex(res.code_variable_find_name) +
             " RunRoom=" + hex(res.run_room_ptr_ptr) +
             " VarGet=" + hex(res.variable_get_value) +
             " VarSet=" + hex(res.variable_set_value) +
             " VarSetDirect=" + hex(res.variable_set_value_direct) +
             " StrClr=" + hex(res.delphi_str_clr) +
             " Draw_Room=" + hex(res.draw_room) +
             " DrawTheRoom=" + hex(res.draw_the_room) +
             " DoAStep=" + hex(res.do_a_step) +
             " PerformEvent=" + hex(res.perform_event_object) +
             " Font=" + hex(res.draw_font_addr));

    return res;
}

} // namespace gmml
