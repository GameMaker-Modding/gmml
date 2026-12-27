#pragma once

#include "core/backend_gms/gms_resolver.h"
#include "core/backend_gms/gms_rvalue.h"
#include "core/runtime.h"

#include <safetyhook.hpp>

#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>

namespace gmml {

class GmsRuntime final : public IGMRuntime {
public:
    explicit GmsRuntime(GMRuntimeKind kind);
    ~GmsRuntime() override;

    bool initialize(RuntimeCallbacks callbacks) override;
    void shutdown() override;

    RuntimeInfo get_info() const override;
    bool is_game_loop_active() const override { return game_loop_active_.load(); }

    bool has_builtin(std::string_view name) const override;
    std::vector<std::string> list_builtins() const override;
    std::optional<GMValue> call_builtin(std::string_view name, std::span<const GMValue> args) override;

    using IGMRuntime::get_global_var;
    using IGMRuntime::set_global_var;
    using IGMRuntime::get_instance_var;
    using IGMRuntime::set_instance_var;

    std::optional<GMValue> get_global_var(std::string_view name, std::span<const int32_t> indices) override;
    bool set_global_var(std::string_view name, const GMValue& value, std::span<const int32_t> indices) override;

    std::optional<GMValue> get_builtin_var(std::string_view name, int32_t array_index = -1) override;
    bool set_builtin_var(std::string_view name, const GMValue& value, int32_t array_index = -1) override;

    std::optional<GMValue> get_instance_var(int32_t inst_id, std::string_view name, std::span<const int32_t> indices) override;
    bool set_instance_var(int32_t inst_id, std::string_view name, const GMValue& value, std::span<const int32_t> indices) override;
    std::vector<std::string> get_instance_var_names(int32_t inst_id) override;

    void* find_instance_ptr(int32_t inst_id) override;
    std::optional<double> get_draw_font() override;
    std::optional<double> get_draw_halign() override;
    std::optional<double> get_draw_valign() override;
    std::vector<std::string> list_yyc_functions() const override;

    bool install_builtin_hook(std::string_view name, BuiltinHookCallback handler) override;
    void remove_builtin_hook(std::string_view name) override;
    bool install_yyc_hook(std::string_view name, BuiltinHookCallback handler) override;
    void remove_yyc_hook(std::string_view name) override;
    void clear_dynamic_hooks() override;

    // Internal trampoline targets invoked by templated detours.
    static void __cdecl dispatch_builtin_detour(size_t slot_idx, GmsRValue& result,
                                                void* selfinst, void* otherinst,
                                                int argc, GmsRValue* args);
    static void __cdecl dispatch_yyc_object_detour(size_t slot_idx, void* selfinst, void* otherinst);
    static GmsRValue* __cdecl dispatch_yyc_script_detour(size_t slot_idx, void* selfinst, void* otherinst,
                                                         GmsRValue* result, int argc, GmsRValue** args);

private:
    static constexpr size_t kMaxBuiltinHookSlots = 64;
    static constexpr size_t kMaxYycObjectSlots   = 32;
    static constexpr size_t kMaxYycScriptSlots   = 32;

    struct DynamicCallSlot {
        bool                   used = false;
        std::string            name;
        BuiltinHookCallback    handler;
        safetyhook::InlineHook hook;
    };

    static void __cdecl hook_function_add(const char* name, GmsTRoutine routine, int argnumb, bool regonly);
    static void __cdecl hook_do_a_step();
    static void __cdecl hook_draw_room();
    static void __cdecl hook_draw_the_room(void* yyrect);
    static uintptr_t __cdecl hook_perform_event(void* self_inst, void* other_inst,
                                                int32_t obj_ind, int32_t ev_type,
                                                int32_t ev_num, uintptr_t arg6);

    void harvest_inlined_function_table();
    void harvest_builtin_vars_table();
    void resolve_instance_lookup();
    GmsTRoutine lookup_builtin(std::string_view name) const;
    int32_t get_instance_id_from_ptr(void* inst);
    bool call_builtin_raw(const char* name, GmsRValue& out, int argc, GmsRValue* args);
    bool call_builtin_raw_on(const char* name, void* self_inst, GmsRValue& out, int argc, GmsRValue* args);
    bool has_legacy_direct_vars() const;
    int32_t find_legacy_var_id_readonly(bool is_global, std::string_view name) const;
    int32_t find_or_alloc_legacy_var_id(bool is_global, const void* inst_or_null, std::string_view name);
    bool legacy_container_has_var(const void* inst_or_null_for_global, int32_t var_id) const;
    bool has_legacy_2d_arrays() const;
    int32_t get_array_length_1d(const GmsRValue& arr);
    std::optional<GMValue> read_indexed_rvalue(GmsRValue& root, std::span<const int32_t> indices);
    bool write_indexed_var(bool is_global, int32_t inst_id, std::string_view name,
                           const GMValue& value, std::span<const int32_t> indices);
    bool make_owned_rvalue(const GMValue& v, GmsRValue& out, GmsCallArena& arena, bool& out_owned, int depth = 0);
    void write_gmvalue_to_rvalue(const GMValue& v, GmsRValue& out);
    void free_rvalue(GmsRValue& rv);
    bool can_free_rvalue() const;

    using GmsGetVarRoutine = bool (__cdecl*)(void* inst, int32_t arr_ind, GmsRValue* out_val);
    using GmsSetVarRoutine = bool (__cdecl*)(void* inst, int32_t arr_ind, GmsRValue* val);
    struct BuiltinVarEntry {
        GmsGetVarRoutine get_fn = nullptr;
        GmsSetVarRoutine set_fn = nullptr;
        bool             can_write = false;
    };

    GMRuntimeKind        kind_ = GMRuntimeKind::Unknown;
    std::string          exe_name_;
    RuntimeCallbacks     callbacks_;
    GmsResolvedAddresses addrs_;

    mutable std::mutex                               builtins_mutex_;
    std::unordered_map<std::string, GmsTRoutine>     builtins_;
    std::unordered_map<std::string, BuiltinVarEntry> builtin_vars_;
    std::unordered_map<std::string, uintptr_t>       yyc_func_map_;
    std::unordered_map<std::string, int32_t>         legacy_mod_global_slots_;
    std::unordered_map<std::string, int32_t>         legacy_mod_inst_slots_;
    std::unordered_map<int32_t, std::string>         legacy_mod_inst_names_;
    int32_t                                          next_legacy_mod_slot_ = 0;
    GmsGetVarRoutine                                 id_getter_ = nullptr;
    bool                                             instance_lookup_resolved_ = false;
    uintptr_t                                        instance_hash_buckets_addr_ = 0; // x86 GMS1 / GMS2.2
    uintptr_t                                        instance_hash_mask_addr_ = 0;    // x86 GMS1 / GMS2.2
    uintptr_t                                        find_instance_fn_ = 0;           // x64 GMS2 FindInstance(id)
    std::atomic<bool>                                table_harvested_{false};
    std::atomic<bool>                                builtin_vars_harvested_{false};
    std::atomic<bool>                                game_loop_active_{false};

    std::mutex                                          dynamic_hooks_mutex_;
    std::array<DynamicCallSlot, kMaxBuiltinHookSlots>   builtin_hook_slots_{};
    std::array<DynamicCallSlot, kMaxYycObjectSlots>     yyc_obj_hook_slots_{};
    std::array<DynamicCallSlot, kMaxYycScriptSlots>     yyc_script_hook_slots_{};

    safetyhook::InlineHook function_add_hook_;
    safetyhook::InlineHook do_a_step_hook_;
    safetyhook::InlineHook draw_room_hook_;
    safetyhook::InlineHook draw_the_room_hook_;
    safetyhook::InlineHook perform_event_hook_;

    static GmsRuntime* s_instance_;
};

} // namespace gmml
