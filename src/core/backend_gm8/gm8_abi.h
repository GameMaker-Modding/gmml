#pragma once

#include "common/gm_value.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gmml {

inline constexpr int32_t kGm8ValueReal   = 0;
inline constexpr int32_t kGm8ValueString = 1;

// Exact 24-byte GM 8.0 / 8.1 / 8.2 Delphi RValue record:
//   +0x00: kind (int32)
//   +0x04: padding (int32)
//   +0x08: val  (double / Real)
//   +0x10: str  (Delphi AnsiString* on GM8.0, UnicodeString* on GM8.1/8.2)
//   +0x14: padding (int32)
#pragma pack(push, 8)
struct Gm8RValue {
    int32_t kind  = kGm8ValueReal;
    int32_t _pad0 = 0;
    double  val   = 0.0;
    void*   str   = nullptr;
    int32_t _pad1 = 0;
};
#pragma pack(pop)

static_assert(sizeof(Gm8RValue) == 24, "Gm8RValue must be 24 bytes (verified against GM8.0/8.1 binaries)");

// Owns temporary Delphi constant-refcount (-1) AnsiString or UnicodeString buffers
// so Delphi RTL never attempts to free our temporary strings.
class Gm8CallArena {
public:
    explicit Gm8CallArena(bool unicode_strings) : unicode_(unicode_strings) {}

    // Allocate a temporary Delphi string pointer (refCount = -1).
    void* make_delphi_string(std::string_view utf8);

    // Convert a GMValue to a temporary Gm8RValue.
    Gm8RValue to_rvalue(const GMValue& v);

private:
    bool unicode_ = false;
    std::vector<std::vector<uint8_t>> buffers_;
};

// Read a Delphi AnsiString (GM80) or UnicodeString (GM81/82) pointer into UTF-8.
std::string gm8_read_delphi_string(const void* delphi_str, bool unicode_strings);

// Convert Gm8RValue into GMValue.
GMValue gm8_rvalue_to_gmvalue(const Gm8RValue& rv, bool unicode_strings);

// Invoke Delphi `register` ABI functions (x86 only):
// TRoutine = function(inst, other: CInstance; numb: Integer; args: array of RValue): RValue;
void gm8_call_routine(uintptr_t fn_addr, void* inst, void* other,
                      int32_t argc, Gm8RValue* args, Gm8RValue* out_result);

// Code_Variable_Find(name: string): Integer;  (EAX = delphi_str) -> EAX
int32_t gm8_call_code_variable_find(uintptr_t fn_addr, void* delphi_str);

// Code_Variable_Find_Name(ind: Integer): string;  (EAX = ind, EDX = &out_delphi_str)
void gm8_call_code_variable_find_name(uintptr_t fn_addr, int32_t var_ind, void** out_str);

// CRoom::GetInstance(room: CRoom, idx: Integer): CInstance;  (EAX = room, EDX = idx) -> EAX
void* gm8_call_room_get_instance(uintptr_t fn_addr, void* room_ptr, int32_t idx);

// Variable_GetValue(id, ind, arrind: Integer; var val: RValue): Boolean;
//   EAX = id, EDX = ind, ECX = arrind, [esp+4] = &val, ret 4 -> AL
bool gm8_call_variable_get_value(uintptr_t fn_addr, int32_t id, int32_t var_ind,
                                 int32_t arr_ind, Gm8RValue* out_val);

// Variable_SetValue(id, ind, arrind: Integer; val: RValue): Boolean;
//   EAX = id, EDX = ind, ECX = arrind, [esp+4] = &val, ret 4 -> AL
bool gm8_call_variable_set_value(uintptr_t fn_addr, int32_t id, int32_t var_ind,
                                 int32_t arr_ind, const Gm8RValue* val);

// Variable_GetValue_Direct(inst: CInstance; ind, arrind: Integer; var val: RValue): Boolean;
bool gm8_call_variable_get_value_direct(uintptr_t fn_addr, void* inst, int32_t var_ind,
                                        int32_t arr_ind, Gm8RValue* out_val);

// Variable_SetValue_Direct(inst: CInstance; ind, arrind: Integer; val: RValue): Boolean;
bool gm8_call_variable_set_value_direct(uintptr_t fn_addr, void* inst, int32_t var_ind,
                                        int32_t arr_ind, const Gm8RValue* val);

// Delphi @UStrClr / @LStrClr(var S: string) to safely release runner-allocated return strings.
void gm8_call_str_clr(uintptr_t clr_addr, void** str_slot);

} // namespace gmml
