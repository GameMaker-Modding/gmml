#pragma once

#include "core/backend_gm8/gm8_abi.h"
#include "core/backend_gm8/gm8_resolver.h"
#include "core/runtime.h"

#include <safetyhook.hpp>

#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <unordered_map>

namespace gmml {

class Gm8Runtime final : public IGMRuntime {
public:
    explicit Gm8Runtime(GMRuntimeKind kind);
    ~Gm8Runtime() override;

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
    void destroy_instance(int32_t target, bool execute_event = true) override;
    int32_t find_asset_index(std::string_view name) override;
    std::optional<double> get_draw_font() override;
    std::optional<double> get_draw_halign() override;
    std::optional<double> get_draw_valign() override;

    bool install_builtin_hook(std::string_view name, BuiltinHookCallback handler) override;
    void remove_builtin_hook(std::string_view name) override;
    void clear_dynamic_hooks() override;

    // Internal C trampoline target invoked by naked Delphi TRoutine detours.
    static void __cdecl dispatch_builtin_detour(size_t slot_idx, void* inst, void* other,
                                                int32_t argc, Gm8RValue* out_result,
                                                int32_t high_idx, Gm8RValue* args_ptr);

private:
    static constexpr size_t kMaxBuiltinHookSlots = 64;

    struct DynamicBuiltinSlot {
        bool                   used = false;
        std::string            name;
        BuiltinHookCallback    handler;
        safetyhook::InlineHook hook;
    };

    static void hook_function_add_mid(SafetyHookContext& ctx);
    static void __cdecl hook_do_a_step();
    static void __cdecl hook_draw_room();
    static void hook_draw_the_room_naked();
    static void __cdecl hook_draw_the_room_c(void* rect_ptr);
    static void hook_perform_event_naked();
    static void __cdecl hook_perform_event_c(void* self_inst, void* other_inst,
                                             int32_t obj_ind, int32_t ev_type, int32_t ev_num);

    uintptr_t lookup_builtin(std::string_view name) const;
    int32_t resolve_var_id(std::string_view name);
    int32_t first_global_builtin_id();
    int32_t get_instance_id_from_ptr(void* inst);
    bool set_instance_var_flat(int32_t inst_id, int32_t var_ind, int32_t flat_idx, const GMValue& value);
    void release_gm8_rvalue(Gm8RValue& rv);
    Gm8RValue make_owned_gm8_string(const std::string& utf8, Gm8CallArena& arena);

    void ensure_asset_cache();

    GMRuntimeKind        kind_ = GMRuntimeKind::GM80;
    bool                 unicode_strings_ = false;
    int32_t              first_global_builtin_id_ = -1;
    int32_t              id_var_id_ = -1;
    std::string          exe_name_;
    RuntimeCallbacks     callbacks_;
    Gm8ResolvedAddresses addrs_;

    mutable std::mutex                         builtins_mutex_;
    std::unordered_map<std::string, uintptr_t> builtins_;
    bool                                       asset_cache_built_ = false;
    std::unordered_map<std::string, int32_t>   asset_cache_;
    std::atomic<bool>                          game_loop_active_{false};

    std::mutex                                         dynamic_hooks_mutex_;
    std::array<DynamicBuiltinSlot, kMaxBuiltinHookSlots> builtin_hook_slots_{};

    safetyhook::MidHook    function_add_hook_;
    safetyhook::InlineHook do_a_step_hook_;
    safetyhook::InlineHook draw_room_hook_;
    safetyhook::InlineHook draw_the_room_hook_;
    safetyhook::InlineHook perform_event_hook_;

    static Gm8Runtime* s_instance_;
};

} // namespace gmml
