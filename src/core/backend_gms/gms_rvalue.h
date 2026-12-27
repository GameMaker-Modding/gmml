#pragma once

#include "common/gm_value.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace gmml {

// Exact GMS1.4 / GMS2 RValue kind constants.
inline constexpr int32_t kGmsMaskKindRValue = 0x00FFFFFF;
inline constexpr int32_t kGmsValueReal      = 0;
inline constexpr int32_t kGmsValueString    = 1;
inline constexpr int32_t kGmsValueArray     = 2;
inline constexpr int32_t kGmsValuePtr       = 3;
inline constexpr int32_t kGmsValueVec3      = 4;
inline constexpr int32_t kGmsValueUndefined = 5;
inline constexpr int32_t kGmsValueObject    = 6;
inline constexpr int32_t kGmsValueInt32     = 7;
inline constexpr int32_t kGmsValueInt64     = 10;
inline constexpr int32_t kGmsValueNull      = 12;
inline constexpr int32_t kGmsValueBool      = 13;
inline constexpr int32_t kGmsValueRef       = 15;
inline constexpr int32_t kGmsValueUnset     = kGmsMaskKindRValue;

struct GmsRefString {
    const char* m_thing = nullptr;
    int32_t     m_refCount = 0;
    int32_t     m_size = 0;
};

// Legacy GMS1.4 / GMS2.2 2D array backing structure (see Runner-VC YYGML.h).
struct GmsRValue;
struct GmsDynamicArrayOfRValue {
    int32_t    length;
    GmsRValue* arr;
};

struct GmsRefDynamicArrayOfRValue {
    int32_t                  refcount;
    GmsDynamicArrayOfRValue* pArray;
    void*                    pOwner;
    int32_t                  visited;
    int32_t                  length;
};

#pragma pack(push, 4)
struct GmsRValue {
    union {
        int32_t                     v32;
        int64_t                     v64;
        double                      val;
        GmsRefString*               pRefString;
        GmsRefDynamicArrayOfRValue* pRefArray;
        void*                       ptr;
    };
    int32_t flags;
    int32_t kind;

    GmsRValue() : v64(0), flags(0), kind(kGmsValueUndefined) {}
};
#pragma pack(pop)

static_assert(sizeof(GmsRValue) == 16, "GmsRValue must be 16 bytes on both x86 and x64");

// Standard built-in GML C++ routine signature.
using GmsTRoutine = void (*)(GmsRValue& result, void* self_inst, void* other_inst, int argc, GmsRValue* args);

// Temporary storage arena that keeps pinned RefStrings alive for the duration of a single GML call.
struct GmsCallArena {
    std::vector<std::string>  owned_strings;
    std::vector<GmsRefString> pinned_refs;

    void reserve(size_t count) {
        owned_strings.reserve(count);
        pinned_refs.reserve(count);
    }

    GmsRValue to_rvalue(const GMValue& v);
};

// Callback used when converting GMS arrays via built-in array_length / array_height_2d / array_get[_2D].
using GmsBuiltinRawFn = std::function<bool(const char* name, GmsRValue& out, int argc, GmsRValue* args)>;

// Legacy 2015 GMS1 runners store raw `const char*` directly in VALUE_STRING RValues
// instead of `GmsRefString*`. Configure once during GmsRuntime initialization.
void gms_set_raw_string_rvalues(bool raw);
bool gms_uses_raw_string_rvalues();

GMValue gms_rvalue_to_gmvalue(const GmsRValue& rv, const GmsBuiltinRawFn& raw_call = nullptr, int depth = 0);

} // namespace gmml
