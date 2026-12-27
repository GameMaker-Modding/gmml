#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace gmml {

struct GMValue {
    enum class Kind : uint8_t {
        Undefined = 0,
        Real,
        Int64,
        Bool,
        String,
        Pointer,
        Array,
    };

    Kind kind = Kind::Undefined;
    double real_val = 0.0;
    int64_t int_val = 0;
    bool bool_val = false;
    uint64_t ptr_val = 0;
    std::string str_val;
    std::vector<GMValue> arr_val;

    static GMValue make_undefined() { return GMValue{}; }

    static GMValue make_real(double v) {
        GMValue out;
        out.kind = Kind::Real;
        out.real_val = v;
        return out;
    }

    static GMValue make_int(int64_t v) {
        GMValue out;
        out.kind = Kind::Int64;
        out.int_val = v;
        out.real_val = static_cast<double>(v);
        return out;
    }

    static GMValue make_bool(bool v) {
        GMValue out;
        out.kind = Kind::Bool;
        out.bool_val = v;
        out.real_val = v ? 1.0 : 0.0;
        return out;
    }

    static GMValue make_string(std::string v) {
        GMValue out;
        out.kind = Kind::String;
        out.str_val = std::move(v);
        return out;
    }

    static GMValue make_pointer(uint64_t v) {
        GMValue out;
        out.kind = Kind::Pointer;
        out.ptr_val = v;
        return out;
    }

    static GMValue make_array(std::vector<GMValue> elems) {
        GMValue out;
        out.kind = Kind::Array;
        out.arr_val = std::move(elems);
        return out;
    }

    bool is_undefined() const { return kind == Kind::Undefined; }
    bool is_number() const { return kind == Kind::Real || kind == Kind::Int64 || kind == Kind::Bool; }
    bool is_string() const { return kind == Kind::String; }

    double as_real(double fallback = 0.0) const {
        switch (kind) {
            case Kind::Real:  return real_val;
            case Kind::Int64: return static_cast<double>(int_val);
            case Kind::Bool:  return bool_val ? 1.0 : 0.0;
            default:          return fallback;
        }
    }

    int64_t as_int64(int64_t fallback = 0) const {
        switch (kind) {
            case Kind::Int64:   return int_val;
            case Kind::Real:    return static_cast<int64_t>(real_val);
            case Kind::Bool:    return bool_val ? 1 : 0;
            case Kind::Pointer: return static_cast<int64_t>(ptr_val);
            default:            return fallback;
        }
    }

    int32_t as_int32(int32_t fallback = 0) const {
        return static_cast<int32_t>(as_int64(fallback));
    }

    bool as_bool() const {
        switch (kind) {
            case Kind::Bool:    return bool_val;
            case Kind::Real:    return real_val >= 0.5;
            case Kind::Int64:   return int_val != 0;
            case Kind::Pointer: return ptr_val != 0;
            case Kind::String:  return !str_val.empty();
            default:            return false;
        }
    }

    std::string to_display_string() const {
        switch (kind) {
            case Kind::Undefined: return "undefined";
            case Kind::Real: {
                double v = real_val;
                if (v == 0.0) return "0";
                if (std::isfinite(v) && std::floor(v) == v && std::abs(v) < 9007199254740992.0) {
                    return std::to_string(static_cast<int64_t>(v));
                }
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%.10g", v);
                return buf;
            }
            case Kind::Int64:   return std::to_string(int_val);
            case Kind::Bool:    return bool_val ? "true" : "false";
            case Kind::String:  return str_val;
            case Kind::Pointer: {
                char buf[32];
                std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(ptr_val));
                return buf;
            }
            case Kind::Array:
                return "[Array(" + std::to_string(arr_val.size()) + ")]";
        }
        return "undefined";
    }

    nlohmann::json to_json() const {
        switch (kind) {
            case Kind::Undefined: return nullptr;
            case Kind::Real:      return real_val;
            case Kind::Int64:     return int_val;
            case Kind::Bool:      return bool_val;
            case Kind::String:    return str_val;
            case Kind::Pointer:   return ptr_val;
            case Kind::Array: {
                nlohmann::json j = nlohmann::json::array();
                for (const auto& e : arr_val) j.push_back(e.to_json());
                return j;
            }
        }
        return nullptr;
    }

    static GMValue from_json(const nlohmann::json& j) {
        if (j.is_null())            return make_undefined();
        if (j.is_boolean())         return make_bool(j.get<bool>());
        if (j.is_number_integer())  return make_real(static_cast<double>(j.get<int64_t>()));
        if (j.is_number_unsigned()) return make_real(static_cast<double>(j.get<uint64_t>()));
        if (j.is_number_float())    return make_real(j.get<double>());
        if (j.is_string())          return make_string(j.get<std::string>());
        if (j.is_array()) {
            std::vector<GMValue> elems;
            elems.reserve(j.size());
            for (const auto& item : j) elems.push_back(from_json(item));
            return make_array(std::move(elems));
        }
        return make_undefined();
    }
};

} // namespace gmml
