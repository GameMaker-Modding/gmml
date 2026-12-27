#pragma once

#include "core/mem_scanner.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace gmml {

struct GmsYycFuncEntry {
    std::string name;
    uintptr_t   func_addr = 0;
};

struct GmsResolvedAddresses {
    // Function registration (x86 Function_Add hook or x64 inlined table pointers).
    uintptr_t function_add = 0;
    uintptr_t the_functions_ptr_addr = 0; // Address of global RFunction* the_functions
    uintptr_t the_numb_addr = 0;          // Address of global int the_numb
    size_t    rfunction_stride = 0;       // 24 (modern GMS2 x64) or 80/88 (legacy)

    // Built-in variable registry (x64 GMS2 builtin_variables[500] for globals like room/fps).
    uintptr_t builtin_vars_array_addr = 0;
    uintptr_t builtin_vars_numb_addr = 0;

    // RValue / RefString release routines for leak-free & dangling-free string handoff.
    uintptr_t free_rvalue_pre = 0;        // GMS1 x86 / GMS2 x64: void FREE_RValue__Pre(GmsRValue*)
    uintptr_t refstring_remove = 0;       // GMS2 x86: void RefString::remove(GmsRefString*)
    uintptr_t rvalue_lock_mutex = 0;      // GMS1 x86 inlined RefString free helpers:
    uintptr_t yy_free = 0;
    uintptr_t refstring_unlink = 0;
    uintptr_t op_delete = 0;
    uintptr_t rvalue_unlock_mutex = 0;
    bool      raw_string_rvalues = false; // Early GMS1 (2015): VALUE_STRING holds raw const char* directly

    // Pre-1.4.1772 GMS1 direct variable access & enumeration (bypasses buggy `push 0` in old variable_* wrappers).
    uintptr_t var_find_alloc_slot = 0;    // int32_t __cdecl Code_Variable_FindAlloc_Slot(const char*)
    uintptr_t var_global_get = 0;         // bool __cdecl Variable_Global_Get(int32_t id, int32_t arr_idx, GmsRValue* out)
    uintptr_t var_global_set = 0;         // bool __cdecl Variable_Global_Set(int32_t id, int32_t arr_idx, GmsRValue* val)
    uintptr_t var_instance_get = 0;       // bool __cdecl Variable_Instance_Get(void* inst, int32_t id, int32_t arr_idx, GmsRValue* out)
    uintptr_t var_instance_set = 0;       // bool __cdecl Variable_Instance_Set(void* inst, int32_t id, int32_t arr_idx, GmsRValue* val)
    uintptr_t legacy_global_ptr_addr = 0; // Address of g_pGlobal (2016) or g_pGlobalMap (2015)
    uintptr_t var_names_array_addr = 0;        // const char*** g_var_names (2015 unified / 2016 dynamic)
    uintptr_t var_names_count_addr = 0;        // int32_t* g_var_count
    uintptr_t global_var_names_array_addr = 0; // 2016 GMS1 compiled global variable names
    uintptr_t global_var_names_count_addr = 0;
    uintptr_t inst_var_names_array_addr = 0;   // 2016 GMS1 compiled instance variable names
    uintptr_t inst_var_names_count_addr = 0;
    int32_t   legacy_inst_map_offset = -1;
    uint8_t   legacy_inst_map_kind = 0;   // 1 = 2015 64-bucket chained map, 2 = 2016 Robin-Hood open map

    // Frame and rendering hooks.
    uintptr_t do_a_step = 0;
    uintptr_t draw_room = 0;
    uintptr_t draw_the_room = 0;
    uintptr_t perform_event_object = 0;

    // Engine draw-state globals (polyfill for GMS1, which lacks native draw_get_font/halign/valign).
    uintptr_t draw_font_addr = 0;
    uintptr_t draw_halign_addr = 0;
    uintptr_t draw_valign_addr = 0;

    // Optional YYC table entries discovered statically from .rdata/.data.
    std::vector<GmsYycFuncEntry> yyc_funcs;
};

GmsResolvedAddresses resolve_gms_addresses(const MemScanner& scanner);

} // namespace gmml
