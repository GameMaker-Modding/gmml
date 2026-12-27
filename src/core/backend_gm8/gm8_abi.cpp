#include "core/backend_gm8/gm8_abi.h"

#include "common/log.h"

#include <windows.h>

#include <cstring>

namespace gmml {

namespace {

#pragma pack(push, 1)
struct Delphi7AnsiHeader {
    int32_t ref_count; // -1 for static/constant literal
    int32_t length;
};

// Delphi 2009/2010 (GM 8.1 / 8.2) unified 12-byte string header used by BOTH
// AnsiString (elem_size = 1) and UnicodeString (elem_size = 2).
struct Delphi2010StrHeader {
    uint16_t code_page; // 1200 (UTF-16LE), 65001 (UTF-8), or ANSI CP
    uint16_t elem_size; // 1 for AnsiString, 2 for UnicodeString
    int32_t  ref_count; // -1 for static/constant literal
    int32_t  length;    // element count
};
#pragma pack(pop)

std::string utf8_to_ansi(std::string_view utf8) {
    if (utf8.empty()) return {};
    std::wstring w = utf8_to_wide(utf8);
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_ACP, 0, w.data(), static_cast<int>(w.size()),
                                     nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_ACP, 0, w.data(), static_cast<int>(w.size()),
                        out.data(), needed, nullptr, nullptr);
    return out;
}

std::string ansi_to_utf8(const char* ansi, int32_t len, UINT cp = CP_ACP) {
    if (!ansi || len <= 0) return {};
    if (cp == CP_UTF8) return std::string(ansi, static_cast<size_t>(len));
    int wlen = MultiByteToWideChar(cp, 0, ansi, len, nullptr, 0);
    if (wlen <= 0) return {};
    std::wstring w(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(cp, 0, ansi, len, w.data(), wlen);
    return wide_to_utf8(w);
}

} // namespace

void* Gm8CallArena::make_delphi_string(std::string_view utf8) {
    if (utf8.empty()) {
        return nullptr; // Empty Delphi string is represented as nil.
    }

    if (unicode_) {
        std::wstring w = utf8_to_wide(utf8);
        const size_t char_bytes = (w.size() + 1) * sizeof(wchar_t);
        std::vector<uint8_t> buf(sizeof(Delphi2010StrHeader) + char_bytes, 0);
        auto* hdr = reinterpret_cast<Delphi2010StrHeader*>(buf.data());
        hdr->code_page = 1200;
        hdr->elem_size = 2;
        hdr->ref_count = -1;
        hdr->length    = static_cast<int32_t>(w.size());
        std::memcpy(buf.data() + sizeof(Delphi2010StrHeader), w.data(), w.size() * sizeof(wchar_t));
        buffers_.push_back(std::move(buf));
        return buffers_.back().data() + sizeof(Delphi2010StrHeader);
    } else {
        std::string a = utf8_to_ansi(utf8);
        const size_t char_bytes = a.size() + 1;
        std::vector<uint8_t> buf(sizeof(Delphi7AnsiHeader) + char_bytes, 0);
        auto* hdr = reinterpret_cast<Delphi7AnsiHeader*>(buf.data());
        hdr->ref_count = -1;
        hdr->length    = static_cast<int32_t>(a.size());
        std::memcpy(buf.data() + sizeof(Delphi7AnsiHeader), a.data(), a.size());
        buffers_.push_back(std::move(buf));
        return buffers_.back().data() + sizeof(Delphi7AnsiHeader);
    }
}

Gm8RValue Gm8CallArena::to_rvalue(const GMValue& v) {
    Gm8RValue out{};
    if (v.kind == GMValue::Kind::String) {
        out.kind = kGm8ValueString;
        out.val  = 0.0;
        if (v.str_val.empty()) {
            out.str = nullptr;
        } else if (unicode_) {
            // In GM 8.1 / 8.2 (Delphi 2010), RValue.str is a UTF-8/ANSI AnsiString (elem_size = 1).
            const size_t char_bytes = v.str_val.size() + 1;
            std::vector<uint8_t> buf(sizeof(Delphi2010StrHeader) + char_bytes, 0);
            auto* hdr = reinterpret_cast<Delphi2010StrHeader*>(buf.data());
            hdr->code_page = 65001;
            hdr->elem_size = 1;
            hdr->ref_count = -1;
            hdr->length    = static_cast<int32_t>(v.str_val.size());
            std::memcpy(buf.data() + sizeof(Delphi2010StrHeader), v.str_val.data(), v.str_val.size());
            buffers_.push_back(std::move(buf));
            out.str = buffers_.back().data() + sizeof(Delphi2010StrHeader);
        } else {
            out.str = make_delphi_string(v.str_val);
        }
    } else {
        out.kind = kGm8ValueReal;
        out.val  = v.as_real(0.0);
        out.str  = nullptr;
    }
    return out;
}

std::string gm8_read_delphi_string(const void* delphi_str, bool unicode_strings) {
    if (!delphi_str) return {};
    const auto* p = static_cast<const uint8_t*>(delphi_str);
    if (unicode_strings) {
        const auto* hdr = reinterpret_cast<const Delphi2010StrHeader*>(p - sizeof(Delphi2010StrHeader));
        if (hdr->length <= 0 || hdr->length > 1000000) return {};
        if (hdr->elem_size == 2) {
            return wide_to_utf8(std::wstring_view(reinterpret_cast<const wchar_t*>(delphi_str),
                                                  static_cast<size_t>(hdr->length)));
        }
        // elem_size == 1 (Delphi 2010 AnsiString, used by GM 8.1/8.2 RValue.str)
        UINT cp = (hdr->code_page == 65001) ? CP_UTF8 : (hdr->code_page ? hdr->code_page : CP_ACP);
        return ansi_to_utf8(reinterpret_cast<const char*>(delphi_str), hdr->length, cp);
    } else {
        const auto* hdr = reinterpret_cast<const Delphi7AnsiHeader*>(p - sizeof(Delphi7AnsiHeader));
        if (hdr->length <= 0 || hdr->length > 1000000) return {};
        return ansi_to_utf8(reinterpret_cast<const char*>(delphi_str), hdr->length, CP_ACP);
    }
}

GMValue gm8_rvalue_to_gmvalue(const Gm8RValue& rv, bool unicode_strings) {
    if (rv.kind == kGm8ValueString) {
        return GMValue::make_string(gm8_read_delphi_string(rv.str, unicode_strings));
    }
    return GMValue::make_real(rv.val);
}

#ifndef _WIN64

void gm8_call_routine(uintptr_t fn_addr, void* inst, void* other,
                      int32_t argc, Gm8RValue* args, Gm8RValue* out_result) {
    // Delphi open array requires a valid non-null dummy buffer even when argc == 0.
    Gm8RValue dummy{};
    Gm8RValue* arr_ptr = (argc > 0 && args != nullptr) ? args : &dummy;
    int32_t high_idx   = (argc > 0) ? (argc - 1) : 0;

    __asm {
        push arr_ptr
        push high_idx
        push out_result
        mov  eax, inst
        mov  edx, other
        mov  ecx, argc
        call fn_addr
    }
}

int32_t gm8_call_code_variable_find(uintptr_t fn_addr, void* delphi_str) {
    int32_t result = -1;
    __asm {
        mov  eax, delphi_str
        call fn_addr
        mov  result, eax
    }
    return result;
}

void gm8_call_code_variable_find_name(uintptr_t fn_addr, int32_t var_ind, void** out_str) {
    if (!fn_addr || !out_str) return;
    __asm {
        mov  eax, var_ind
        mov  edx, out_str
        call fn_addr
    }
}

void* gm8_call_room_get_instance(uintptr_t fn_addr, void* room_ptr, int32_t idx) {
    if (!fn_addr || !room_ptr) return nullptr;
    void* inst = nullptr;
    __asm {
        mov  eax, room_ptr
        mov  edx, idx
        call fn_addr
        mov  inst, eax
    }
    return inst;
}

bool gm8_call_variable_get_value(uintptr_t fn_addr, int32_t id, int32_t var_ind,
                                 int32_t arr_ind, Gm8RValue* out_val) {
    uint8_t ok = 0;
    __asm {
        push out_val
        mov  eax, id
        mov  edx, var_ind
        mov  ecx, arr_ind
        call fn_addr
        mov  ok, al
    }
    return ok != 0;
}

bool gm8_call_variable_set_value(uintptr_t fn_addr, int32_t id, int32_t var_ind,
                                 int32_t arr_ind, const Gm8RValue* val) {
    uint8_t ok = 0;
    __asm {
        push val
        mov  eax, id
        mov  edx, var_ind
        mov  ecx, arr_ind
        call fn_addr
        mov  ok, al
    }
    return ok != 0;
}

bool gm8_call_variable_get_value_direct(uintptr_t fn_addr, void* inst, int32_t var_ind,
                                        int32_t arr_ind, Gm8RValue* out_val) {
    uint8_t ok = 0;
    __asm {
        push out_val
        mov  eax, inst
        mov  edx, var_ind
        mov  ecx, arr_ind
        call fn_addr
        mov  ok, al
    }
    return ok != 0;
}

bool gm8_call_variable_set_value_direct(uintptr_t fn_addr, void* inst, int32_t var_ind,
                                        int32_t arr_ind, const Gm8RValue* val) {
    uint8_t ok = 0;
    __asm {
        push val
        mov  eax, inst
        mov  edx, var_ind
        mov  ecx, arr_ind
        call fn_addr
        mov  ok, al
    }
    return ok != 0;
}

void gm8_call_str_clr(uintptr_t clr_addr, void** str_slot) {
    if (!clr_addr || !str_slot || !*str_slot) return;
    __asm {
        mov  eax, str_slot
        call clr_addr
    }
}

#endif // !_WIN64

} // namespace gmml
