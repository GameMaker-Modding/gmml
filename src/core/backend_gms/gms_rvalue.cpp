#include "core/backend_gms/gms_rvalue.h"

#include <cstring>

namespace gmml {

namespace {
bool g_gms_raw_string_rvalues = false;
}

void gms_set_raw_string_rvalues(bool raw) {
    g_gms_raw_string_rvalues = raw;
}

bool gms_uses_raw_string_rvalues() {
    return g_gms_raw_string_rvalues;
}

GmsRValue GmsCallArena::to_rvalue(const GMValue& v) {
    GmsRValue out{};
    switch (v.kind) {
        case GMValue::Kind::Undefined:
            out.kind = kGmsValueUndefined;
            out.v64  = 0;
            break;
        case GMValue::Kind::Real:
            out.kind = kGmsValueReal;
            out.val  = v.real_val;
            break;
        case GMValue::Kind::Int64:
            // Prefer VALUE_REAL for integer arguments within double precision so older GMS1 builtins accept them seamlessly.
            out.kind = kGmsValueReal;
            out.val  = static_cast<double>(v.int_val);
            break;
        case GMValue::Kind::Bool:
            out.kind = kGmsValueReal;
            out.val  = v.bool_val ? 1.0 : 0.0;
            break;
        case GMValue::Kind::Pointer:
            out.kind = kGmsValuePtr;
            out.ptr  = reinterpret_cast<void*>(static_cast<uintptr_t>(v.ptr_val));
            break;
        case GMValue::Kind::String: {
            owned_strings.push_back(v.str_val);
            const std::string& stored = owned_strings.back();
            out.kind = kGmsValueString;
            if (g_gms_raw_string_rvalues) {
                out.ptr = const_cast<char*>(stored.c_str());
            } else {
                // Refcount pinned high so temporary RefString is never freed by runner's allocator.
                GmsRefString ref{};
                ref.m_thing    = stored.c_str();
                ref.m_refCount = 0x10000000;
                ref.m_size     = static_cast<int32_t>(stored.size());
                pinned_refs.push_back(ref);
                out.pRefString = &pinned_refs.back();
            }
            break;
        }
        case GMValue::Kind::Array:
            out.kind = kGmsValueUndefined;
            out.v64  = 0;
            break;
    }
    return out;
}

GMValue gms_rvalue_to_gmvalue(const GmsRValue& rv, const GmsBuiltinRawFn& raw_call, int depth) {
    const int32_t k = rv.kind & kGmsMaskKindRValue;
    switch (k) {
        case kGmsValueReal:
            return GMValue::make_real(rv.val);
        case kGmsValueInt32:
            return GMValue::make_int(rv.v32);
        case kGmsValueInt64:
            return GMValue::make_int(rv.v64);
        case kGmsValueBool:
            return GMValue::make_bool(rv.val >= 0.5 || rv.v32 != 0);
        case kGmsValueString: {
            if (g_gms_raw_string_rvalues) {
                if (rv.ptr) {
                    return GMValue::make_string(static_cast<const char*>(rv.ptr));
                }
                return GMValue::make_string("");
            }
            if (rv.pRefString && rv.pRefString->m_thing) {
                return GMValue::make_string(rv.pRefString->m_thing);
            }
            return GMValue::make_string("");
        }
        case kGmsValuePtr:
        case kGmsValueObject:
            return GMValue::make_pointer(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(rv.ptr)));
        case kGmsValueRef:
            // Modern GameMaker 2023/2024+ stores typed handles as (type << 32) | id in v64;
            // low 32 bits (v32) hold the numeric asset / room / instance ID.
            return GMValue::make_int(static_cast<int64_t>(rv.v32));
        case kGmsValueArray: {
            std::vector<GMValue> elems;
            if (depth >= 8) {
                return GMValue::make_array(std::move(elems));
            }
            // Use runner built-ins so both legacy GMS1/GMS2.2 (1D + 2D grids) and modern GMS2.3+ (nested arrays) work cleanly.
            if (raw_call) {
                GmsRValue arg_arr = rv;
                GmsRValue len_res{};
                const bool has_modern_len = raw_call("array_length", len_res, 1, &arg_arr);

                // Legacy GMS1.4 / GMS2.2 2D grid array (array_height_2d > 1): return nested [[row0], [row1], ...]
                if (!has_modern_len) {
                    GmsRValue h_res{};
                    if (raw_call("array_height_2d", h_res, 1, &arg_arr)) {
                        const int32_t height = static_cast<int32_t>(gms_rvalue_to_gmvalue(h_res, nullptr, depth + 1).as_int64(0));
                        if (height > 1 && height <= 512) {
                            elems.reserve(static_cast<size_t>(height));
                            for (int32_t r = 0; r < height; ++r) {
                                GmsRValue len2_args[2] = {rv, GmsRValue{}};
                                len2_args[1].kind = kGmsValueReal;
                                len2_args[1].val  = static_cast<double>(r);
                                GmsRValue w_res{};
                                int32_t width = 0;
                                if (raw_call("array_length_2d", w_res, 2, len2_args)) {
                                    width = static_cast<int32_t>(gms_rvalue_to_gmvalue(w_res, nullptr, depth + 1).as_int64(0));
                                }
                                std::vector<GMValue> row_vals;
                                if (width > 0 && width <= 1024) {
                                    row_vals.reserve(static_cast<size_t>(width));
                                    for (int32_t c = 0; c < width; ++c) {
                                        GmsRValue get2_args[3] = {rv, GmsRValue{}, GmsRValue{}};
                                        get2_args[1].kind = kGmsValueReal;
                                        get2_args[1].val  = static_cast<double>(r);
                                        get2_args[2].kind = kGmsValueReal;
                                        get2_args[2].val  = static_cast<double>(c);
                                        GmsRValue cell{};
                                        if (raw_call("array_get_2D", cell, 3, get2_args)) {
                                            row_vals.push_back(gms_rvalue_to_gmvalue(cell, raw_call, depth + 1));
                                        }
                                    }
                                }
                                elems.push_back(GMValue::make_array(std::move(row_vals)));
                            }
                            return GMValue::make_array(std::move(elems));
                        }
                    }
                }

                bool got_len = has_modern_len;
                if (!got_len) {
                    got_len = raw_call("array_length_1d", len_res, 1, &arg_arr);
                }
                if (got_len) {
                    const int32_t len = static_cast<int32_t>(gms_rvalue_to_gmvalue(len_res, nullptr, depth + 1).as_int64(0));
                    if (len > 0 && len <= 4096) {
                        GmsRValue test_elem{};
                        GmsRValue get_args[2] = {rv, GmsRValue{}};
                        get_args[1].kind = kGmsValueReal;
                        get_args[1].val  = 0.0;
                        if (raw_call("array_get", test_elem, 2, get_args)) {
                            elems.reserve(static_cast<size_t>(len));
                            elems.push_back(gms_rvalue_to_gmvalue(test_elem, raw_call, depth + 1));
                            for (int32_t i = 1; i < len; ++i) {
                                get_args[1].val = static_cast<double>(i);
                                GmsRValue elem{};
                                if (raw_call("array_get", elem, 2, get_args)) {
                                    elems.push_back(gms_rvalue_to_gmvalue(elem, raw_call, depth + 1));
                                }
                            }
                            return GMValue::make_array(std::move(elems));
                        }
                    }
                    return GMValue::make_array(std::move(elems));
                }
            }
            // Fallback: GMS1.4 / GMS2.2 RefDynamicArrayOfRValue layout (row 0).
            if (rv.pRefArray && rv.pRefArray->pArray && rv.pRefArray->length > 0 && rv.pRefArray->length <= 4096) {
                const auto& row0 = rv.pRefArray->pArray[0];
                if (row0.arr && row0.length > 0 && row0.length <= 4096) {
                    elems.reserve(static_cast<size_t>(row0.length));
                    for (int32_t i = 0; i < row0.length; ++i) {
                        elems.push_back(gms_rvalue_to_gmvalue(row0.arr[i], nullptr, depth + 1));
                    }
                }
            }
            return GMValue::make_array(std::move(elems));
        }
        case kGmsValueUndefined:
        case kGmsValueNull:
        case kGmsValueUnset:
        default:
            return GMValue::make_undefined();
    }
}

} // namespace gmml
