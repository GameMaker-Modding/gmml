#pragma once

#include "common/gm_value.h"
#include "common/pe_utils.h"
#include "core/hook_bus.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gmml {

struct RuntimeInfo {
    GMRuntimeKind kind = GMRuntimeKind::Unknown;
    PeArch        arch = PeArch::Unknown;
    std::string   exe_name;
    size_t        builtin_count = 0;
    size_t        yyc_func_count = 0;
    bool          hooks_ready = false;
    bool          step_hooked = false;
    bool          draw_hooked = false;
    bool          draw_world_hooked = false;
    bool          event_hooked = false;
};

struct InstanceSummary {
    int32_t     id = -1;
    int32_t     object_index = -1;
    std::string object_name;
    double      x = 0.0;
    double      y = 0.0;
    double      hspeed = 0.0;
    double      vspeed = 0.0;
    int32_t     sprite_index = -1;
    double      image_index = 0.0;
    bool        visible = true;
    bool        solid = false;
    double      bbox_left = 0.0;
    double      bbox_top = 0.0;
    double      bbox_right = 0.0;
    double      bbox_bottom = 0.0;
};

struct InstanceVarEntry {
    std::string name;
    GMValue     value;
    std::string display;
    int32_t     array_index = -1;
    bool        editable = true;
};

struct InstanceVarGroup {
    std::string                   name;
    std::vector<InstanceVarEntry> vars;
};

struct InstanceDetail {
    InstanceSummary summary;
    std::vector<InstanceVarGroup> builtin_groups;
    std::vector<int32_t> alarms; // alarm[0..11]
    std::vector<std::pair<std::string, GMValue>> custom_vars;
};

struct RuntimeCallbacks {
    std::function<void()> on_step_pre;
    std::function<void()> on_step_post;
    std::function<void()> on_draw_world;
    std::function<void()> on_draw_gui;
    std::function<bool(int32_t obj_idx, int32_t ev_type, int32_t ev_num)> has_event_hook;
    std::function<void(EventHookContext&)> on_event_pre;
    std::function<void(EventHookContext&)> on_event_post;
};

// Engine-agnostic Hardware/Runtime Abstraction Layer implemented by GM8 and GMS backends.
class IGMRuntime {
public:
    virtual ~IGMRuntime() = default;

    virtual bool initialize(RuntimeCallbacks callbacks) = 0;
    virtual void shutdown() = 0;

    virtual RuntimeInfo get_info() const = 0;
    virtual bool is_game_loop_active() const = 0;

    // Built-in GML function dispatch (callable from game main thread).
    virtual bool has_builtin(std::string_view name) const = 0;
    virtual std::vector<std::string> list_builtins() const = 0;
    virtual std::optional<GMValue> call_builtin(std::string_view name, std::span<const GMValue> args) = 0;

    // Variable reflection (empty indices = scalar; {i} = 1D; {i, j} = 2D; ...).
    // - global_var:  user-defined `global.<name>` variables.
    // - builtin_var: engine built-in global variables (`room`, `fps`, `room_caption`, `view_xview[i]`, etc.).
    virtual std::optional<GMValue> get_global_var(std::string_view name, std::span<const int32_t> indices) = 0;
    virtual bool set_global_var(std::string_view name, const GMValue& value, std::span<const int32_t> indices) = 0;

    virtual std::optional<GMValue> get_builtin_var(std::string_view name, int32_t array_index = -1) = 0;
    virtual bool set_builtin_var(std::string_view name, const GMValue& value, int32_t array_index = -1) = 0;

    virtual std::optional<GMValue> get_instance_var(int32_t inst_id, std::string_view name, std::span<const int32_t> indices) = 0;
    virtual bool set_instance_var(int32_t inst_id, std::string_view name, const GMValue& value, std::span<const int32_t> indices) = 0;
    virtual std::vector<std::string> get_instance_var_names(int32_t inst_id) = 0;

    // Convenience wrappers for scalar / 1D access.
    std::optional<GMValue> get_global_var(std::string_view name, int32_t array_index = -1) {
        return (array_index >= 0) ? get_global_var(name, std::span<const int32_t>(&array_index, 1))
                                  : get_global_var(name, std::span<const int32_t>{});
    }
    bool set_global_var(std::string_view name, const GMValue& value, int32_t array_index = -1) {
        return (array_index >= 0) ? set_global_var(name, value, std::span<const int32_t>(&array_index, 1))
                                  : set_global_var(name, value, std::span<const int32_t>{});
    }
    std::optional<GMValue> get_instance_var(int32_t inst_id, std::string_view name, int32_t array_index = -1) {
        return (array_index >= 0) ? get_instance_var(inst_id, name, std::span<const int32_t>(&array_index, 1))
                                  : get_instance_var(inst_id, name, std::span<const int32_t>{});
    }
    bool set_instance_var(int32_t inst_id, std::string_view name, const GMValue& value, int32_t array_index = -1) {
        return (array_index >= 0) ? set_instance_var(inst_id, name, value, std::span<const int32_t>(&array_index, 1))
                                  : set_instance_var(inst_id, name, value, std::span<const int32_t>{});
    }

    // Asset and room helpers (default implementations built on call_builtin, overridable by backends).
    virtual int32_t get_current_room_id();
    virtual std::string get_room_name(int32_t room_id);
    virtual std::string get_object_name(int32_t obj_id);
    virtual std::string get_sprite_name(int32_t spr_id);
    virtual std::string get_path_name(int32_t path_id);
    virtual int32_t find_asset_index(std::string_view name);
    virtual double get_fps();

    // Internal draw-state readers used by CoreApp to save/restore engine draw state around mod draw hooks.
    virtual std::optional<double> get_draw_font();
    virtual std::optional<double> get_draw_halign();
    virtual std::optional<double> get_draw_valign();

    // Instance enumeration, lookup, lifecycle & inspection helpers.
    virtual void* find_instance_ptr(int32_t inst_id) { (void)inst_id; return nullptr; }
    virtual void destroy_instance(int32_t target, bool execute_event = true);
    virtual std::vector<int32_t> list_instance_ids(int32_t obj_or_all = -3);
    virtual std::vector<InstanceSummary> list_instances(std::string_view object_filter = "");
    virtual std::optional<InstanceDetail> inspect_instance(int32_t inst_id);

    // Thread-local `self` / `other` execution context stack (used by `gm.with()`, `call_builtin`,
    // and event/builtin/YYC hook callbacks; nesting follows GML `with` semantics).
    struct ScopedInstanceContext {
        ScopedInstanceContext(void* self_ptr, void* other_ptr, int32_t self_id = -1, int32_t other_id = -1);
        ~ScopedInstanceContext();
        ScopedInstanceContext(const ScopedInstanceContext&) = delete;
        ScopedInstanceContext& operator=(const ScopedInstanceContext&) = delete;
    };
    static void*   current_self_ptr();
    static void*   current_other_ptr();
    static int32_t current_self_id();
    static int32_t current_other_id();

    // YYC / script metadata (populated on YYC runners).
    virtual std::vector<std::string> list_yyc_functions() const { return {}; }

    // On-demand dynamic hooks for individual built-in GML functions and YYC symbols.
    virtual bool install_builtin_hook(std::string_view name, BuiltinHookCallback handler) {
        (void)name; (void)handler; return false;
    }
    virtual void remove_builtin_hook(std::string_view name) { (void)name; }
    virtual bool install_yyc_hook(std::string_view name, BuiltinHookCallback handler) {
        (void)name; (void)handler; return false;
    }
    virtual void remove_yyc_hook(std::string_view name) { (void)name; }
    virtual void clear_dynamic_hooks() {}
};

} // namespace gmml
