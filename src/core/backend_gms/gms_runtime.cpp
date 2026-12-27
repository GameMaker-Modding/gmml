#include "core/backend_gms/gms_runtime.h"

#include "common/log.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <utility>

namespace gmml {

namespace {

thread_local uint64_t t_gms_builtin_reenter_mask = 0;
thread_local uint32_t t_gms_yyc_obj_reenter_mask = 0;
thread_local uint32_t t_gms_yyc_script_reenter_mask = 0;

template <size_t Slot>
void __cdecl gms_builtin_detour_thunk(GmsRValue& result, void* selfinst, void* otherinst,
                                      int argc, GmsRValue* args) {
    GmsRuntime::dispatch_builtin_detour(Slot, result, selfinst, otherinst, argc, args);
}

template <size_t Slot>
void __cdecl gms_yyc_obj_detour_thunk(void* selfinst, void* otherinst) {
    GmsRuntime::dispatch_yyc_object_detour(Slot, selfinst, otherinst);
}

template <size_t Slot>
GmsRValue* __cdecl gms_yyc_script_detour_thunk(void* selfinst, void* otherinst,
                                               GmsRValue* result, int argc, GmsRValue** args) {
    return GmsRuntime::dispatch_yyc_script_detour(Slot, selfinst, otherinst, result, argc, args);
}

template <size_t... Is>
constexpr std::array<void*, sizeof...(Is)> make_gms_builtin_detours(std::index_sequence<Is...>) {
    return {reinterpret_cast<void*>(&gms_builtin_detour_thunk<Is>)...};
}

template <size_t... Is>
constexpr std::array<void*, sizeof...(Is)> make_gms_yyc_obj_detours(std::index_sequence<Is...>) {
    return {reinterpret_cast<void*>(&gms_yyc_obj_detour_thunk<Is>)...};
}

template <size_t... Is>
constexpr std::array<void*, sizeof...(Is)> make_gms_yyc_script_detours(std::index_sequence<Is...>) {
    return {reinterpret_cast<void*>(&gms_yyc_script_detour_thunk<Is>)...};
}

} // namespace

GmsRuntime* GmsRuntime::s_instance_ = nullptr;

GmsRuntime::GmsRuntime(GMRuntimeKind kind) : kind_(kind) {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    exe_name_ = wide_to_utf8(std::filesystem::path(path).filename().wstring());
}

GmsRuntime::~GmsRuntime() {
    shutdown();
}

bool GmsRuntime::initialize(RuntimeCallbacks callbacks) {
    callbacks_  = std::move(callbacks);
    s_instance_ = this;

    MemScanner scanner(GetModuleHandleW(nullptr));
    addrs_ = resolve_gms_addresses(scanner);
    gms_set_raw_string_rvalues(addrs_.raw_string_rvalues);

    // Refine VM vs YYC classification using actual discovered YYGMLFuncs table entries.
    const bool has_yyc_table = !addrs_.yyc_funcs.empty();
    if (kind_ == GMRuntimeKind::GMS1_VM || kind_ == GMRuntimeKind::GMS1_YYC) {
        kind_ = has_yyc_table ? GMRuntimeKind::GMS1_YYC : GMRuntimeKind::GMS1_VM;
    } else if (kind_ == GMRuntimeKind::GMS2_VM || kind_ == GMRuntimeKind::GMS2_YYC) {
        kind_ = has_yyc_table ? GMRuntimeKind::GMS2_YYC : GMRuntimeKind::GMS2_VM;
    }

    yyc_func_map_.reserve(addrs_.yyc_funcs.size());
    for (const auto& entry : addrs_.yyc_funcs) {
        yyc_func_map_[entry.name] = entry.func_addr;
    }

    if (addrs_.function_add) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.function_add),
            reinterpret_cast<void*>(&GmsRuntime::hook_function_add));
        if (h) {
            function_add_hook_ = std::move(*h);
            log_info("GmsRuntime", "Hooked Function_Add");
        } else {
            log_warn("GmsRuntime", "Failed to hook Function_Add");
        }
    }

    if (addrs_.do_a_step) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.do_a_step),
            reinterpret_cast<void*>(&GmsRuntime::hook_do_a_step));
        if (h) {
            do_a_step_hook_ = std::move(*h);
            log_info("GmsRuntime", "Hooked DoAStep");
        } else {
            log_warn("GmsRuntime", "Failed to hook DoAStep");
        }
    }

    if (addrs_.draw_room) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.draw_room),
            reinterpret_cast<void*>(&GmsRuntime::hook_draw_room));
        if (h) {
            draw_room_hook_ = std::move(*h);
            log_info("GmsRuntime", "Hooked Draw_Room");
        } else {
            log_warn("GmsRuntime", "Failed to hook Draw_Room");
        }
    }

    if (addrs_.draw_the_room) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.draw_the_room),
            reinterpret_cast<void*>(&GmsRuntime::hook_draw_the_room));
        if (h) {
            draw_the_room_hook_ = std::move(*h);
            log_info("GmsRuntime", "Hooked DrawTheRoom");
        } else {
            log_warn("GmsRuntime", "Failed to hook DrawTheRoom");
        }
    }

    if (addrs_.perform_event_object) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.perform_event_object),
            reinterpret_cast<void*>(&GmsRuntime::hook_perform_event));
        if (h) {
            perform_event_hook_ = std::move(*h);
            log_info("GmsRuntime", "Hooked Perform_Event_Object");
        } else {
            log_warn("GmsRuntime", "Failed to hook Perform_Event_Object");
        }
    }

    // If attaching to an already-running GMS2 x64 process, harvest right away.
    harvest_inlined_function_table();
    harvest_builtin_vars_table();

    return do_a_step_hook_.enabled() || draw_room_hook_.enabled();
}

void GmsRuntime::shutdown() {
    clear_dynamic_hooks();
    perform_event_hook_ = {};
    draw_the_room_hook_ = {};
    draw_room_hook_     = {};
    do_a_step_hook_     = {};
    function_add_hook_  = {};
    if (s_instance_ == this) {
        s_instance_ = nullptr;
    }
}

RuntimeInfo GmsRuntime::get_info() const {
    RuntimeInfo info;
    info.kind = kind_;
#ifdef _WIN64
    info.arch = PeArch::X64;
#else
    info.arch = PeArch::X86;
#endif
    info.exe_name          = exe_name_;
    info.yyc_func_count    = addrs_.yyc_funcs.size();
    info.step_hooked       = do_a_step_hook_.enabled();
    info.draw_hooked       = draw_room_hook_.enabled();
    info.draw_world_hooked = draw_the_room_hook_.enabled();
    info.event_hooked      = perform_event_hook_.enabled();
    info.hooks_ready       = info.step_hooked || info.draw_hooked;
    {
        std::lock_guard lock(builtins_mutex_);
        info.builtin_count = builtins_.size();
    }
    return info;
}

void __cdecl GmsRuntime::hook_function_add(const char* name, GmsTRoutine routine, int argnumb, bool regonly) {
    GmsRuntime* self = s_instance_;
    if (self && name && name[0] != '\0' && routine) {
        std::lock_guard lock(self->builtins_mutex_);
        self->builtins_[name] = routine;
    }
    if (self && self->function_add_hook_) {
        self->function_add_hook_.ccall<void>(name, routine, argnumb, regonly);
    }
}

void GmsRuntime::harvest_inlined_function_table() {
#ifdef _WIN64
    if (!addrs_.the_functions_ptr_addr || !addrs_.the_numb_addr) {
        return;
    }
    const int32_t count = *reinterpret_cast<const int32_t*>(addrs_.the_numb_addr);
    const uintptr_t arr_base = *reinterpret_cast<const uintptr_t*>(addrs_.the_functions_ptr_addr);
    if (count <= 0 || count > 20000 || !arr_base) {
        return;
    }

    // Modern GMS2 x64 RFunction entry (24 bytes): { const char* name; TRoutine routine; int64 meta; }
    struct RFunc24 {
        const char* name;
        GmsTRoutine routine;
        int64_t     meta;
    };
    static_assert(sizeof(RFunc24) == 24);

    // 2022 GMS2 x64 RFunction entry (80 bytes): { char name[64]; TRoutine routine; int32 argnumb; int32 regonly; }
    struct RFunc80 {
        char        name[64];
        GmsTRoutine routine;
        int32_t     argnumb;
        int32_t     regonly;
    };
    static_assert(sizeof(RFunc80) == 80);

    size_t added = 0;
    {
        std::lock_guard lock(builtins_mutex_);
        if (builtins_.size() >= static_cast<size_t>(count)) {
            table_harvested_.store(true);
            return;
        }

        if (addrs_.rfunction_stride == 80) {
            const auto* entries = reinterpret_cast<const RFunc80*>(arr_base);
            for (int32_t i = 0; i < count; ++i) {
                GmsTRoutine r = entries[i].routine;
                if (r && entries[i].name[0] != '\0') {
                    size_t len = 0;
                    while (len < sizeof(entries[i].name) && entries[i].name[len] != '\0') ++len;
                    if (len > 0 && len < sizeof(entries[i].name)) {
                        builtins_[std::string(entries[i].name, len)] = r;
                        ++added;
                    }
                }
            }
        } else {
            const auto* entries = reinterpret_cast<const RFunc24*>(arr_base);
            for (int32_t i = 0; i < count; ++i) {
                const char* n = entries[i].name;
                GmsTRoutine r = entries[i].routine;
                if (n && r && reinterpret_cast<uintptr_t>(n) > 0x10000) {
                    builtins_[n] = r;
                    ++added;
                }
            }
        }
    }

    if (added > 0) {
        table_harvested_.store(true);
        log_info("GmsRuntime", "Harvested " + std::to_string(added) + " built-in functions from table (stride=" +
                               std::to_string(addrs_.rfunction_stride ? addrs_.rfunction_stride : 24) + ")");
    }

    // Fallback for runners where "variable_global_exists" was copied via vectorized movups (e.g. 2022 GMS2 x64):
    // locate FREE_RValue__Pre directly inside the harvested F_VariableGlobalExists routine.
    if (!addrs_.free_rvalue_pre) {
        if (GmsTRoutine vge_fn = lookup_builtin("variable_global_exists")) {
            MemScanner scanner(GetModuleHandleW(nullptr));
            const uintptr_t fn_va = reinterpret_cast<uintptr_t>(vge_fn);
            if (scanner.is_in_exec_section(fn_va + 0x100)) {
                const auto* b = reinterpret_cast<const uint8_t*>(fn_va);
                for (size_t k = 0; k + 15 <= 0x160 && scanner.is_in_exec_section(fn_va + k + 15); ++k) {
                    if (b[k] == 0xF6 && b[k + 1] == 0xC2 && b[k + 2] == 0x46 &&
                        b[k + 3] == 0x74 && b[k + 5] == 0x48 && b[k + 6] == 0x8D &&
                        b[k + 10] == 0xE8) {
                        auto free_fn = MemScanner::decode_rel32_branch(fn_va + k + 10);
                        if (free_fn && scanner.is_in_exec_section(*free_fn)) {
                            addrs_.free_rvalue_pre = *free_fn;
                            char buf[32];
                            std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(*free_fn));
                            log_info("GmsRuntime", std::string("Resolved x64 FREE_RValue__Pre from table at ") + buf);
                            break;
                        }
                    }
                }
            }
        }
    }
#endif
}

void GmsRuntime::harvest_builtin_vars_table() {
    if (!addrs_.builtin_vars_array_addr || !addrs_.builtin_vars_numb_addr) {
        return;
    }
    const int32_t count = *reinterpret_cast<const int32_t*>(addrs_.builtin_vars_numb_addr);
    if (count <= 0 || count > 500) {
        return;
    }

    // RVarRoutine layout is 16 bytes on x86 and 32 bytes on x64:
    //   { const char* name; get_fn; set_fn; uintptr_t canwrite; }
    struct RVarRoutine {
        const char*      name;
        GmsGetVarRoutine get_fn;
        GmsSetVarRoutine set_fn;
        uintptr_t        canwrite;
    };
    static_assert(sizeof(RVarRoutine) == sizeof(uintptr_t) * 4);

    const auto* entries = reinterpret_cast<const RVarRoutine*>(addrs_.builtin_vars_array_addr);

    // Instance built-ins (x, y, speed, ...) are registered before InitGlobalVariables()
    // and require a non-null CInstance*. Locate the start of global built-ins (`argument_relative`,
    // `debug_mode`, or `room`) so get_builtin_var / set_builtin_var never invoke an instance getter with nullptr.
    int32_t global_start = -1;
    GmsGetVarRoutine found_id_getter = nullptr;
    for (int32_t i = 0; i < count; ++i) {
        const char* n = entries[i].name;
        if (!n || reinterpret_cast<uintptr_t>(n) <= 0x10000) continue;
        if (!found_id_getter && std::strcmp(n, "id") == 0 && entries[i].get_fn) {
            found_id_getter = entries[i].get_fn;
        }
        if (global_start < 0 &&
            (std::strcmp(n, "argument_relative") == 0 ||
             std::strcmp(n, "debug_mode") == 0 ||
             std::strcmp(n, "room") == 0)) {
            global_start = i;
        }
    }
    if (global_start < 0) return;

    std::lock_guard lock(builtins_mutex_);
    if (found_id_getter) {
        id_getter_ = found_id_getter;
    }
    size_t added = 0;
    for (int32_t i = global_start; i < count; ++i) {
        const char* n = entries[i].name;
        if (!n || !entries[i].get_fn || reinterpret_cast<uintptr_t>(n) <= 0x10000) continue;
        if (std::strncmp(n, "argument", 8) == 0) continue;
        const bool writable = (entries[i].set_fn != nullptr) && ((entries[i].canwrite & 0xFF) != 0);
        builtin_vars_[n] = BuiltinVarEntry{entries[i].get_fn, entries[i].set_fn, writable};
        ++added;
    }
    if (added > 0) {
        builtin_vars_harvested_.store(true);
        log_info("GmsRuntime", "Harvested " + std::to_string(added) + " global built-in variables");
    }
}

void __cdecl GmsRuntime::hook_do_a_step() {
    GmsRuntime* self = s_instance_;
    if (!self) return;

    if (!self->table_harvested_.load()) {
        self->harvest_inlined_function_table();
    }
    if (!self->builtin_vars_harvested_.load()) {
        self->harvest_builtin_vars_table();
    }
    self->game_loop_active_.store(true);

    if (self->callbacks_.on_step_pre) {
        self->callbacks_.on_step_pre();
    }

    self->do_a_step_hook_.ccall<void>();

    if (self->callbacks_.on_step_post) {
        self->callbacks_.on_step_post();
    }
}

void __cdecl GmsRuntime::hook_draw_room() {
    GmsRuntime* self = s_instance_;
    if (!self) return;

    self->draw_room_hook_.ccall<void>();

    // Right after Draw_Room returns, the D3D9/D3D11 frame is still open and GUI projection is active.
    if (self->callbacks_.on_draw_gui) {
        self->callbacks_.on_draw_gui();
    }
}

void __cdecl GmsRuntime::hook_draw_the_room(void* yyrect) {
    GmsRuntime* self = s_instance_;
    if (!self) return;

    self->draw_the_room_hook_.ccall<void>(yyrect);

    // Active view/camera world projection is still bound right after DrawTheRoom completes.
    if (self->callbacks_.on_draw_world) {
        self->callbacks_.on_draw_world();
    }
}

uintptr_t __cdecl GmsRuntime::hook_perform_event(void* self_inst, void* other_inst,
                                                 int32_t obj_ind, int32_t ev_type,
                                                 int32_t ev_num, uintptr_t arg6) {
    GmsRuntime* rt = s_instance_;
    if (!rt) return 0;

    if (!rt->callbacks_.has_event_hook || !rt->callbacks_.has_event_hook(obj_ind, ev_type, ev_num)) {
        return rt->perform_event_hook_.ccall<uintptr_t>(self_inst, other_inst, obj_ind, ev_type, ev_num, arg6);
    }

    EventHookContext ctx;
    ctx.self_id      = rt->get_instance_id_from_ptr(self_inst);
    ctx.other_id     = rt->get_instance_id_from_ptr(other_inst);
    ctx.object_index = obj_ind;
    ctx.event_type   = ev_type;
    ctx.event_number = ev_num;

    ScopedInstanceContext inst_ctx(self_inst, other_inst, ctx.self_id, ctx.other_id);

    if (rt->callbacks_.on_event_pre) {
        rt->callbacks_.on_event_pre(ctx);
    }
    uintptr_t ret = 0;
    if (!ctx.cancel) {
        ret = rt->perform_event_hook_.ccall<uintptr_t>(self_inst, other_inst, obj_ind, ev_type, ev_num, arg6);
        if (rt->callbacks_.on_event_post) {
            rt->callbacks_.on_event_post(ctx);
        }
    }
    return ret;
}

int32_t GmsRuntime::get_instance_id_from_ptr(void* inst) {
    if (!inst) return -1;
    GmsGetVarRoutine getter = nullptr;
    {
        std::lock_guard lock(builtins_mutex_);
        getter = id_getter_;
    }
    if (!getter) return -1;
    GmsRValue rv{};
    if (!getter(inst, INT32_MIN, &rv)) return -1;
    GMValue v = gms_rvalue_to_gmvalue(rv);
    free_rvalue(rv);
    return v.as_int32(-1);
}

void GmsRuntime::write_gmvalue_to_rvalue(const GMValue& v, GmsRValue& out) {
    out = GmsRValue{};
    if (v.kind == GMValue::Kind::String) {
        GmsCallArena arena;
        bool owned = false;
        make_owned_rvalue(v, out, arena, owned);
        // Ownership transfers to caller; do NOT free_rvalue(out).
    } else if (v.kind == GMValue::Kind::Undefined) {
        out.kind = kGmsValueUndefined;
    } else if (v.kind == GMValue::Kind::Bool) {
        out.kind = kGmsValueReal;
        out.val  = v.bool_val ? 1.0 : 0.0;
    } else {
        out.kind = kGmsValueReal;
        out.val  = v.as_real(0.0);
    }
}

bool GmsRuntime::install_builtin_hook(std::string_view name, BuiltinHookCallback handler) {
    if (name == "string_copy") {
        log_warn("GmsRuntime", "Hooking string_copy is disallowed (used internally for RefString ownership)");
        return false;
    }
    GmsTRoutine target = lookup_builtin(name);
    if (!target) {
        log_warn("GmsRuntime", "Cannot hook unknown GMS built-in: " + std::string(name));
        return false;
    }

    static const auto kDetours = make_gms_builtin_detours(std::make_index_sequence<kMaxBuiltinHookSlots>{});
    std::lock_guard lock(dynamic_hooks_mutex_);

    for (auto& slot : builtin_hook_slots_) {
        if (slot.used && slot.name == name) {
            slot.handler = std::move(handler);
            return true;
        }
    }

    for (size_t i = 0; i < kMaxBuiltinHookSlots; ++i) {
        auto& slot = builtin_hook_slots_[i];
        if (!slot.used) {
            auto h = safetyhook::InlineHook::create(reinterpret_cast<void*>(target), kDetours[i]);
            if (!h) {
                log_warn("GmsRuntime", "Failed to hook GMS built-in: " + std::string(name));
                return false;
            }
            slot.used    = true;
            slot.name    = std::string(name);
            slot.handler = std::move(handler);
            slot.hook    = std::move(*h);
            log_info("GmsRuntime", "Hooked GMS built-in: " + slot.name);
            return true;
        }
    }

    log_warn("GmsRuntime", "Maximum GMS dynamic built-in hook slots reached");
    return false;
}

void GmsRuntime::remove_builtin_hook(std::string_view name) {
    std::lock_guard lock(dynamic_hooks_mutex_);
    for (auto& slot : builtin_hook_slots_) {
        if (slot.used && slot.name == name) {
            slot.hook    = {};
            slot.handler = nullptr;
            slot.name.clear();
            slot.used = false;
            break;
        }
    }
}

bool GmsRuntime::install_yyc_hook(std::string_view name, BuiltinHookCallback handler) {
    uintptr_t target = 0;
    if (auto it = yyc_func_map_.find(std::string(name)); it != yyc_func_map_.end()) {
        target = it->second;
    }
    if (!target) {
        log_warn("GmsRuntime", "Cannot hook unknown YYC function: " + std::string(name));
        return false;
    }

    const bool is_object_fn = (name.rfind("gml_Object_", 0) == 0);
    std::lock_guard lock(dynamic_hooks_mutex_);

    if (is_object_fn) {
        static const auto kDetours = make_gms_yyc_obj_detours(std::make_index_sequence<kMaxYycObjectSlots>{});
        for (auto& slot : yyc_obj_hook_slots_) {
            if (slot.used && slot.name == name) {
                slot.handler = std::move(handler);
                return true;
            }
        }
        for (size_t i = 0; i < kMaxYycObjectSlots; ++i) {
            auto& slot = yyc_obj_hook_slots_[i];
            if (!slot.used) {
                auto h = safetyhook::InlineHook::create(reinterpret_cast<void*>(target), kDetours[i]);
                if (!h) {
                    log_warn("GmsRuntime", "Failed to hook YYC object function: " + std::string(name));
                    return false;
                }
                slot.used    = true;
                slot.name    = std::string(name);
                slot.handler = std::move(handler);
                slot.hook    = std::move(*h);
                log_info("GmsRuntime", "Hooked YYC object function: " + slot.name);
                return true;
            }
        }
    } else {
        static const auto kDetours = make_gms_yyc_script_detours(std::make_index_sequence<kMaxYycScriptSlots>{});
        for (auto& slot : yyc_script_hook_slots_) {
            if (slot.used && slot.name == name) {
                slot.handler = std::move(handler);
                return true;
            }
        }
        for (size_t i = 0; i < kMaxYycScriptSlots; ++i) {
            auto& slot = yyc_script_hook_slots_[i];
            if (!slot.used) {
                auto h = safetyhook::InlineHook::create(reinterpret_cast<void*>(target), kDetours[i]);
                if (!h) {
                    log_warn("GmsRuntime", "Failed to hook YYC script function: " + std::string(name));
                    return false;
                }
                slot.used    = true;
                slot.name    = std::string(name);
                slot.handler = std::move(handler);
                slot.hook    = std::move(*h);
                log_info("GmsRuntime", "Hooked YYC script function: " + slot.name);
                return true;
            }
        }
    }

    log_warn("GmsRuntime", "Maximum YYC hook slots reached for: " + std::string(name));
    return false;
}

void GmsRuntime::remove_yyc_hook(std::string_view name) {
    std::lock_guard lock(dynamic_hooks_mutex_);
    auto clear_from = [&](auto& arr) {
        for (auto& slot : arr) {
            if (slot.used && slot.name == name) {
                slot.hook    = {};
                slot.handler = nullptr;
                slot.name.clear();
                slot.used = false;
                return true;
            }
        }
        return false;
    };
    if (!clear_from(yyc_obj_hook_slots_)) {
        clear_from(yyc_script_hook_slots_);
    }
}

void GmsRuntime::clear_dynamic_hooks() {
    std::lock_guard lock(dynamic_hooks_mutex_);
    auto clear_all = [](auto& arr) {
        for (auto& slot : arr) {
            if (slot.used) {
                slot.hook    = {};
                slot.handler = nullptr;
                slot.name.clear();
                slot.used = false;
            }
        }
    };
    clear_all(builtin_hook_slots_);
    clear_all(yyc_obj_hook_slots_);
    clear_all(yyc_script_hook_slots_);
}

void __cdecl GmsRuntime::dispatch_builtin_detour(size_t slot_idx, GmsRValue& result,
                                                 void* selfinst, void* otherinst,
                                                 int argc, GmsRValue* args) {
    GmsRuntime* rt = s_instance_;
    if (!rt || slot_idx >= kMaxBuiltinHookSlots) return;

    auto& slot = rt->builtin_hook_slots_[slot_idx];
    const uint64_t mask = (1ULL << slot_idx);
    if ((t_gms_builtin_reenter_mask & mask) != 0 || !slot.handler) {
        slot.hook.ccall<void>(&result, selfinst, otherinst, argc, args);
        return;
    }

    struct ReenterGuard {
        uint64_t m;
        ReenterGuard(uint64_t b) : m(b) { t_gms_builtin_reenter_mask |= m; }
        ~ReenterGuard() { t_gms_builtin_reenter_mask &= ~m; }
    } guard(mask);

    auto raw_cb = [rt](const char* bname, GmsRValue& bout, int bargc, GmsRValue* bargs) {
        return rt->call_builtin_raw(bname, bout, bargc, bargs);
    };

    BuiltinCallContext ctx;
    ctx.name     = slot.name;
    ctx.self_id  = rt->get_instance_id_from_ptr(selfinst);
    ctx.other_id = rt->get_instance_id_from_ptr(otherinst);
    if (argc > 0 && args) {
        ctx.args.reserve(static_cast<size_t>(argc));
        for (int i = 0; i < argc; ++i) {
            ctx.args.push_back(gms_rvalue_to_gmvalue(args[i], raw_cb));
        }
    }

    ctx.call_original = [&](std::span<const GMValue> call_args) -> GMValue {
        const bool use_owned = rt->can_free_rvalue();
        GmsCallArena arena;
        arena.reserve(call_args.size());
        std::vector<GmsRValue> raw;
        std::vector<size_t> owned_indices;
        raw.reserve(call_args.size());
        for (size_t i = 0; i < call_args.size(); ++i) {
            if (use_owned && call_args[i].kind == GMValue::Kind::String) {
                GmsRValue owned{};
                bool is_owned = false;
                rt->make_owned_rvalue(call_args[i], owned, arena, is_owned);
                raw.push_back(owned);
                if (is_owned) owned_indices.push_back(i);
            } else {
                raw.push_back(arena.to_rvalue(call_args[i]));
            }
        }
        GmsRValue tmp_res{};
        slot.hook.ccall<void>(&tmp_res, selfinst, otherinst,
                              static_cast<int>(raw.size()), raw.empty() ? nullptr : raw.data());
        for (size_t idx : owned_indices) {
            rt->free_rvalue(raw[idx]);
        }
        GMValue out = gms_rvalue_to_gmvalue(tmp_res, raw_cb);
        rt->free_rvalue(tmp_res);
        return out;
    };

    BuiltinHookCallback handler = slot.handler;
    {
        ScopedInstanceContext inst_ctx(selfinst, otherinst, ctx.self_id, ctx.other_id);
        handler(ctx);
    }
    rt->write_gmvalue_to_rvalue(ctx.result, result);
}

void __cdecl GmsRuntime::dispatch_yyc_object_detour(size_t slot_idx, void* selfinst, void* otherinst) {
    GmsRuntime* rt = s_instance_;
    if (!rt || slot_idx >= kMaxYycObjectSlots) return;

    auto& slot = rt->yyc_obj_hook_slots_[slot_idx];
    const uint32_t mask = (1u << slot_idx);
    if ((t_gms_yyc_obj_reenter_mask & mask) != 0 || !slot.handler) {
        slot.hook.ccall<void>(selfinst, otherinst);
        return;
    }

    struct ReenterGuard {
        uint32_t m;
        ReenterGuard(uint32_t b) : m(b) { t_gms_yyc_obj_reenter_mask |= m; }
        ~ReenterGuard() { t_gms_yyc_obj_reenter_mask &= ~m; }
    } guard(mask);

    BuiltinCallContext ctx;
    ctx.name     = slot.name;
    ctx.self_id  = rt->get_instance_id_from_ptr(selfinst);
    ctx.other_id = rt->get_instance_id_from_ptr(otherinst);
    ctx.call_original = [&](std::span<const GMValue>) -> GMValue {
        slot.hook.ccall<void>(selfinst, otherinst);
        return GMValue::make_undefined();
    };

    BuiltinHookCallback handler = slot.handler;
    {
        ScopedInstanceContext inst_ctx(selfinst, otherinst, ctx.self_id, ctx.other_id);
        handler(ctx);
    }
}

GmsRValue* __cdecl GmsRuntime::dispatch_yyc_script_detour(size_t slot_idx, void* selfinst, void* otherinst,
                                                          GmsRValue* result, int argc, GmsRValue** args) {
    GmsRuntime* rt = s_instance_;
    if (!rt || slot_idx >= kMaxYycScriptSlots) return result;

    auto& slot = rt->yyc_script_hook_slots_[slot_idx];
    const uint32_t mask = (1u << slot_idx);
    if ((t_gms_yyc_script_reenter_mask & mask) != 0 || !slot.handler) {
        return slot.hook.ccall<GmsRValue*>(selfinst, otherinst, result, argc, args);
    }

    struct ReenterGuard {
        uint32_t m;
        ReenterGuard(uint32_t b) : m(b) { t_gms_yyc_script_reenter_mask |= m; }
        ~ReenterGuard() { t_gms_yyc_script_reenter_mask &= ~m; }
    } guard(mask);

    auto raw_cb = [rt](const char* bname, GmsRValue& bout, int bargc, GmsRValue* bargs) {
        return rt->call_builtin_raw(bname, bout, bargc, bargs);
    };

    BuiltinCallContext ctx;
    ctx.name     = slot.name;
    ctx.self_id  = rt->get_instance_id_from_ptr(selfinst);
    ctx.other_id = rt->get_instance_id_from_ptr(otherinst);
    if (argc > 0 && args) {
        ctx.args.reserve(static_cast<size_t>(argc));
        for (int i = 0; i < argc; ++i) {
            ctx.args.push_back(args[i] ? gms_rvalue_to_gmvalue(*args[i], raw_cb) : GMValue::make_undefined());
        }
    }

    ctx.call_original = [&](std::span<const GMValue> call_args) -> GMValue {
        const bool use_owned = rt->can_free_rvalue();
        GmsCallArena arena;
        arena.reserve(call_args.size());
        std::vector<GmsRValue> raw;
        std::vector<GmsRValue*> raw_ptrs;
        std::vector<size_t> owned_indices;
        raw.reserve(call_args.size());
        raw_ptrs.reserve(call_args.size());
        for (size_t i = 0; i < call_args.size(); ++i) {
            if (use_owned && call_args[i].kind == GMValue::Kind::String) {
                GmsRValue owned{};
                bool is_owned = false;
                rt->make_owned_rvalue(call_args[i], owned, arena, is_owned);
                raw.push_back(owned);
                if (is_owned) owned_indices.push_back(i);
            } else {
                raw.push_back(arena.to_rvalue(call_args[i]));
            }
        }
        for (auto& rv : raw) raw_ptrs.push_back(&rv);

        GmsRValue tmp_res{};
        slot.hook.ccall<GmsRValue*>(selfinst, otherinst, &tmp_res,
                                    static_cast<int>(raw_ptrs.size()),
                                    raw_ptrs.empty() ? nullptr : raw_ptrs.data());
        for (size_t idx : owned_indices) {
            rt->free_rvalue(raw[idx]);
        }
        GMValue out = gms_rvalue_to_gmvalue(tmp_res, raw_cb);
        rt->free_rvalue(tmp_res);
        return out;
    };

    BuiltinHookCallback handler = slot.handler;
    {
        ScopedInstanceContext inst_ctx(selfinst, otherinst, ctx.self_id, ctx.other_id);
        handler(ctx);
    }
    if (result) {
        rt->write_gmvalue_to_rvalue(ctx.result, *result);
    }
    return result;
}

GmsTRoutine GmsRuntime::lookup_builtin(std::string_view name) const {
    std::lock_guard lock(builtins_mutex_);
    auto it = builtins_.find(std::string(name));
    if (it != builtins_.end()) return it->second;
    return nullptr;
}

bool GmsRuntime::has_builtin(std::string_view name) const {
    return lookup_builtin(name) != nullptr;
}

std::vector<std::string> GmsRuntime::list_builtins() const {
    std::lock_guard lock(builtins_mutex_);
    std::vector<std::string> names;
    names.reserve(builtins_.size());
    for (const auto& [k, _] : builtins_) names.push_back(k);
    std::sort(names.begin(), names.end());
    return names;
}

bool GmsRuntime::call_builtin_raw(const char* name, GmsRValue& out, int argc, GmsRValue* args) {
    return call_builtin_raw_on(name, nullptr, out, argc, args);
}

bool GmsRuntime::call_builtin_raw_on(const char* name, void* self_inst, GmsRValue& out, int argc, GmsRValue* args) {
    GmsTRoutine fn = lookup_builtin(name);
    if (!fn) return false;
    out = GmsRValue{};
    fn(out, self_inst, nullptr, argc, args);
    return true;
}

bool GmsRuntime::can_free_rvalue() const {
    return addrs_.free_rvalue_pre != 0 ||
           addrs_.refstring_remove != 0 ||
           (addrs_.raw_string_rvalues && addrs_.yy_free != 0) ||
           (addrs_.rvalue_lock_mutex != 0 && addrs_.yy_free != 0 &&
            addrs_.refstring_unlink != 0 && addrs_.op_delete != 0 &&
            addrs_.rvalue_unlock_mutex != 0);
}

void GmsRuntime::free_rvalue(GmsRValue& rv) {
    const int32_t kind = rv.kind & kGmsMaskKindRValue;
    if (kind == kGmsValueReal || kind == kGmsValueInt32 || kind == kGmsValueInt64 ||
        kind == kGmsValueBool || kind == kGmsValueUndefined || kind == kGmsValueNull ||
        kind == kGmsValueUnset || kind == kGmsValueRef) {
        rv.kind  = kGmsValueUndefined;
        rv.flags = 0;
        rv.v64   = 0;
        return;
    }

    // Never touch temporary pinned RefStrings created in our local GmsCallArena.
    if (kind == kGmsValueString && !addrs_.raw_string_rvalues) {
        if (!rv.pRefString || rv.pRefString->m_refCount <= 0 || rv.pRefString->m_refCount >= 0x08000000) {
            rv.kind  = kGmsValueUndefined;
            rv.flags = 0;
            rv.v64   = 0;
            return;
        }
    }

    if (addrs_.free_rvalue_pre) {
        // GMS2 x64 & 2015/2016 GMS1 x86: native FREE_RValue__Pre handles VALUE_STRING, VALUE_ARRAY, and VALUE_OBJECT.
        if (kind == kGmsValueString || kind == kGmsValueArray || kind == kGmsValueObject) {
            auto fn = reinterpret_cast<void (__cdecl*)(GmsRValue*)>(addrs_.free_rvalue_pre);
            fn(&rv);
        }
    } else if (kind == kGmsValueString) {
        if (addrs_.raw_string_rvalues && addrs_.yy_free) {
            if (rv.ptr) {
                auto yyfree_fn = reinterpret_cast<void (__cdecl*)(const void*)>(addrs_.yy_free);
                yyfree_fn(rv.ptr);
            }
        } else if (addrs_.refstring_remove) {
            // GMS2 x86: RefString::remove(GmsRefString*)
            auto fn = reinterpret_cast<void (__cdecl*)(GmsRefString*)>(addrs_.refstring_remove);
            fn(rv.pRefString);
        } else if (addrs_.rvalue_lock_mutex && addrs_.yy_free && addrs_.refstring_unlink &&
                   addrs_.op_delete && addrs_.rvalue_unlock_mutex) {
            // GMS1 x86: exact runner mutex-protected RefString decrement & cleanup sequence
            auto lock_fn   = reinterpret_cast<void (__cdecl*)()>(addrs_.rvalue_lock_mutex);
            auto unlock_fn = reinterpret_cast<void (__cdecl*)()>(addrs_.rvalue_unlock_mutex);
            auto yyfree_fn = reinterpret_cast<void (__cdecl*)(const void*)>(addrs_.yy_free);
            auto unlink_fn = reinterpret_cast<void (__thiscall*)(GmsRefString*)>(addrs_.refstring_unlink);
            auto del_fn    = reinterpret_cast<void (__cdecl*)(void*)>(addrs_.op_delete);

            GmsRefString* rs = rv.pRefString;
            lock_fn();
            if (--rs->m_refCount == 0) {
                if (rs->m_thing) {
                    yyfree_fn(rs->m_thing);
                }
                rs->m_thing = nullptr;
                rs->m_size  = 0;
                unlink_fn(rs);
                del_fn(rs);
            }
            unlock_fn();
        }
    }

    rv.kind  = kGmsValueUndefined;
    rv.flags = 0;
    rv.v64   = 0;
}

bool GmsRuntime::has_legacy_direct_vars() const {
    return !has_builtin("variable_instance_get") &&
           addrs_.var_find_alloc_slot != 0 &&
           addrs_.var_global_get != 0 &&
           addrs_.var_global_set != 0 &&
           addrs_.var_instance_get != 0 &&
           addrs_.var_instance_set != 0;
}

int32_t GmsRuntime::find_legacy_var_id_readonly(bool is_global, std::string_view name) const {
    // 1. Check built-in variable table (0..builtin_numb-1)
    if (!is_global && addrs_.builtin_vars_array_addr && addrs_.builtin_vars_numb_addr) {
        const int32_t bcount = *reinterpret_cast<const int32_t*>(addrs_.builtin_vars_numb_addr);
        if (bcount > 0 && bcount <= 500) {
            struct RVarRoutine {
                const char*      name;
                GmsGetVarRoutine get_fn;
                GmsSetVarRoutine set_fn;
                uintptr_t        canwrite;
            };
            const auto* entries = reinterpret_cast<const RVarRoutine*>(addrs_.builtin_vars_array_addr);
            for (int32_t i = 0; i < bcount; ++i) {
                const char* n = entries[i].name;
                if (n && reinterpret_cast<uintptr_t>(n) > 0x10000 && name == n) {
                    return i;
                }
            }
        }
    }

    auto scan_name_table = [&](uintptr_t arr_addr, uintptr_t cnt_addr) -> int32_t {
        if (!arr_addr || !cnt_addr) return -1;
        const char* const* var_names = *reinterpret_cast<const char* const* const*>(arr_addr);
        const int32_t var_count      = *reinterpret_cast<const int32_t*>(cnt_addr);
        if (!var_names || var_count <= 0 || var_count > 200000) return -1;
        for (int32_t i = 0; i < var_count; ++i) {
            const char* n = var_names[i];
            if (n && reinterpret_cast<uintptr_t>(n) > 0x10000 && name == n) {
                return 100000 + i;
            }
        }
        return -1;
    };

    // 2. 2016 GMS1 split compiled variable tables (global vs instance)
    if (is_global && addrs_.global_var_names_array_addr) {
        if (int32_t id = scan_name_table(addrs_.global_var_names_array_addr, addrs_.global_var_names_count_addr); id >= 0) {
            return id;
        }
        std::lock_guard lock(builtins_mutex_);
        if (auto it = legacy_mod_global_slots_.find(std::string(name)); it != legacy_mod_global_slots_.end()) {
            return 100000 + it->second;
        }
        return -1;
    }
    if (!is_global && addrs_.inst_var_names_array_addr) {
        if (int32_t id = scan_name_table(addrs_.inst_var_names_array_addr, addrs_.inst_var_names_count_addr); id >= 0) {
            return id;
        }
        std::lock_guard lock(builtins_mutex_);
        if (auto it = legacy_mod_inst_slots_.find(std::string(name)); it != legacy_mod_inst_slots_.end()) {
            return 100000 + it->second;
        }
        return -1;
    }

    // 3. 2015 GMS1 unified variable name table
    return scan_name_table(addrs_.var_names_array_addr, addrs_.var_names_count_addr);
}

int32_t GmsRuntime::find_or_alloc_legacy_var_id(bool is_global, const void* inst_or_null, std::string_view name) {
    if (int32_t existing = find_legacy_var_id_readonly(is_global, name); existing >= 0) {
        return existing;
    }

    // 2016 GMS1 with split compiled tables: allocate a non-colliding high slot ID in open_map
    // so new mod variables never collide with compiled data.win slot indices 0..compiled_count-1.
    if (addrs_.legacy_inst_map_kind == 2 &&
        (addrs_.global_var_names_array_addr || addrs_.inst_var_names_array_addr)) {
        const uint8_t* obj = static_cast<const uint8_t*>(inst_or_null);
        if (!obj && addrs_.legacy_global_ptr_addr) {
            obj = *reinterpret_cast<const uint8_t* const*>(addrs_.legacy_global_ptr_addr);
        }
        // Only allocate high synthetic slots when the object uses open_map (not fixed-size flat m_yyvars).
        if (!obj || *reinterpret_cast<const uint8_t* const*>(obj + 4) != nullptr) {
            return -1;
        }

        std::lock_guard lock(builtins_mutex_);
        if (next_legacy_mod_slot_ == 0) {
            int32_t max_compiled = 0;
            if (addrs_.global_var_names_count_addr) {
                max_compiled = std::max(max_compiled, *reinterpret_cast<const int32_t*>(addrs_.global_var_names_count_addr));
            }
            if (addrs_.inst_var_names_count_addr) {
                max_compiled = std::max(max_compiled, *reinterpret_cast<const int32_t*>(addrs_.inst_var_names_count_addr));
            }
            next_legacy_mod_slot_ = max_compiled + 1024;
        }
        const std::string key(name);
        if (is_global) {
            auto [it, inserted] = legacy_mod_global_slots_.emplace(key, next_legacy_mod_slot_);
            if (inserted) ++next_legacy_mod_slot_;
            return 100000 + it->second;
        } else {
            auto [it, inserted] = legacy_mod_inst_slots_.emplace(key, next_legacy_mod_slot_);
            if (inserted) {
                legacy_mod_inst_names_[it->second] = key;
                ++next_legacy_mod_slot_;
            }
            return 100000 + it->second;
        }
    }

    // 2015 GMS1 unified table: delegate directly to runner's Code_Variable_FindAlloc_Slot.
    auto find_alloc = reinterpret_cast<int32_t (__cdecl*)(const char*)>(addrs_.var_find_alloc_slot);
    const std::string name_z(name);
    return find_alloc(name_z.c_str());
}

bool GmsRuntime::legacy_container_has_var(const void* inst_or_null_for_global, int32_t var_id) const {
    if (var_id < 0) return false;
    if (var_id < 10000) return true; // built-in variable

#ifdef _WIN64
    (void)inst_or_null_for_global;
#else
    if (addrs_.legacy_inst_map_kind == 1) {
        // 2015 GMS1: global_ptr_addr points directly to the 64-bucket CHashMap*; CInstance stores it at +offset.
        const uint8_t* map = nullptr;
        if (!inst_or_null_for_global) {
            if (addrs_.legacy_global_ptr_addr) {
                map = *reinterpret_cast<const uint8_t* const*>(addrs_.legacy_global_ptr_addr);
            }
        } else if (addrs_.legacy_inst_map_offset >= 0) {
            map = *reinterpret_cast<const uint8_t* const*>(
                static_cast<const uint8_t*>(inst_or_null_for_global) + addrs_.legacy_inst_map_offset);
        }
        if (!map) return false;
        const int bucket = var_id & 63;
        const auto* node = *reinterpret_cast<const uint8_t* const*>(map + 4 + bucket * 4);
        for (int guard = 0; node && guard < 1024; ++guard) {
            if (*reinterpret_cast<const int32_t*>(node + 0x18) == var_id) return true;
            node = *reinterpret_cast<const uint8_t* const*>(node + 0);
        }
        return false;
    }

    if (addrs_.legacy_inst_map_kind == 2) {
        // 2016 GMS1: both g_pGlobal and CInstance are YYObjectBase* with Robin-Hood map at +offset
        // (and optional chained 64-bucket map at +0x18 when [+0x10] == 0).
        const uint8_t* obj = static_cast<const uint8_t*>(inst_or_null_for_global);
        if (!obj) {
            if (!addrs_.legacy_global_ptr_addr) return false;
            obj = *reinterpret_cast<const uint8_t* const*>(addrs_.legacy_global_ptr_addr);
        }
        if (!obj) return false;

        if (*reinterpret_cast<const uint32_t*>(obj + 0x10) == 0) {
            const auto* cmap = *reinterpret_cast<const uint8_t* const*>(obj + 0x18);
            if (cmap) {
                const int bucket = var_id & 63;
                const auto* node = *reinterpret_cast<const uint8_t* const*>(cmap + 4 + bucket * 4);
                for (int guard = 0; node && guard < 1024; ++guard) {
                    if (*reinterpret_cast<const int32_t*>(node + 8) == var_id) return true;
                    node = *reinterpret_cast<const uint8_t* const*>(node + 0);
                }
                return false;
            }
        }

        if (addrs_.legacy_inst_map_offset >= 0) {
            const auto* open_map = *reinterpret_cast<const uint8_t* const*>(obj + addrs_.legacy_inst_map_offset);
            if (open_map) {
                const int32_t slot_target = var_id - 100000;
                const int32_t cap = *reinterpret_cast<const int32_t*>(open_map + 0);
                const auto* slots = *reinterpret_cast<const uint8_t* const*>(open_map + 0x10);
                if (slots && cap > 0 && cap <= 65536) {
                    for (int32_t s = 0; s < cap; ++s) {
                        const uint32_t hash = *reinterpret_cast<const uint32_t*>(slots + static_cast<size_t>(s) * 12u + 8u);
                        if (hash != 0 && *reinterpret_cast<const int32_t*>(slots + static_cast<size_t>(s) * 12u + 0u) == slot_target) {
                            return true;
                        }
                    }
                }
                return false;
            }
        }
        // Fallback: if flat m_yyvars array ([obj+4]) is populated, let Variable_*_Get inspect it.
        return *reinterpret_cast<const uint8_t* const*>(obj + 4) != nullptr;
    }
#endif
    return true;
}

bool GmsRuntime::has_legacy_2d_arrays() const {
    return !has_builtin("array_length") &&
           lookup_builtin("array_get_2D") != nullptr &&
           lookup_builtin("array_set_2D") != nullptr;
}

int32_t GmsRuntime::get_array_length_1d(const GmsRValue& arr) {
    if ((arr.kind & kGmsMaskKindRValue) != kGmsValueArray) return 0;
    GmsRValue arg = arr;
    GmsRValue res{};
    if (call_builtin_raw("array_length", res, 1, &arg) ||
        call_builtin_raw("array_length_1d", res, 1, &arg)) {
        const int32_t len = static_cast<int32_t>(gms_rvalue_to_gmvalue(res).as_int64(0));
        free_rvalue(res);
        return len;
    }
    return 0;
}

bool GmsRuntime::make_owned_rvalue(const GMValue& v, GmsRValue& out, GmsCallArena& arena, bool& out_owned, int depth) {
    out_owned = false;
    if (v.kind == GMValue::Kind::String) {
        // Allocate a runner-owned RefString (m_refCount == 1) via the game's own string_copy(str, 1, len)
        // using an isolated local arena so nested array construction never invalidates RefString pointers.
        GmsCallArena local_arena;
        local_arena.reserve(1);
        GmsRValue tmp_args[3];
        tmp_args[0]      = local_arena.to_rvalue(v);
        tmp_args[1].kind = kGmsValueReal;
        tmp_args[1].val  = 1.0;
        tmp_args[2].kind = kGmsValueReal;
        tmp_args[2].val  = static_cast<double>(v.str_val.size());
        if (call_builtin_raw("string_copy", out, 3, tmp_args)) {
            out_owned = true;
            return true;
        }
    } else if (v.kind == GMValue::Kind::Array && depth < 8) {
        const bool legacy_2d = has_legacy_2d_arrays();
        bool is_2d = false;
        if (legacy_2d) {
            for (const auto& elem : v.arr_val) {
                if (elem.kind == GMValue::Kind::Array) {
                    is_2d = true;
                    break;
                }
            }
        }

        if (legacy_2d && is_2d) {
            GmsRValue zero{};
            zero.kind = kGmsValueReal;
            zero.val  = 0.0;
            if (!call_builtin_raw("array_create", out, 1, &zero)) {
                out = GmsRValue{};
                return false;
            }
            out_owned = true;
            for (size_t r = 0; r < v.arr_val.size(); ++r) {
                const auto& row = v.arr_val[r];
                if (row.kind == GMValue::Kind::Array) {
                    for (size_t c = 0; c < row.arr_val.size(); ++c) {
                        GmsCallArena cell_arena;
                        cell_arena.reserve(1);
                        GmsRValue cell_rv{};
                        bool cell_owned = false;
                        make_owned_rvalue(row.arr_val[c], cell_rv, cell_arena, cell_owned, depth + 1);
                        GmsRValue set2_args[4] = {out, GmsRValue{}, GmsRValue{}, cell_rv};
                        set2_args[1].kind = kGmsValueReal;
                        set2_args[1].val  = static_cast<double>(r);
                        set2_args[2].kind = kGmsValueReal;
                        set2_args[2].val  = static_cast<double>(c);
                        GmsRValue dummy{};
                        call_builtin_raw("array_set_2D", dummy, 4, set2_args);
                        free_rvalue(dummy);
                        if (cell_owned) free_rvalue(cell_rv);
                    }
                } else {
                    GmsCallArena cell_arena;
                    cell_arena.reserve(1);
                    GmsRValue cell_rv{};
                    bool cell_owned = false;
                    make_owned_rvalue(row, cell_rv, cell_arena, cell_owned, depth + 1);
                    GmsRValue set2_args[4] = {out, GmsRValue{}, GmsRValue{}, cell_rv};
                    set2_args[1].kind = kGmsValueReal;
                    set2_args[1].val  = static_cast<double>(r);
                    set2_args[2].kind = kGmsValueReal;
                    set2_args[2].val  = 0.0;
                    GmsRValue dummy{};
                    call_builtin_raw("array_set_2D", dummy, 4, set2_args);
                    free_rvalue(dummy);
                    if (cell_owned) free_rvalue(cell_rv);
                }
            }
            return true;
        }

        GmsRValue sz{};
        sz.kind = kGmsValueReal;
        sz.val  = static_cast<double>(v.arr_val.size());
        if (!call_builtin_raw("array_create", out, 1, &sz)) {
            out = GmsRValue{};
            return false;
        }
        out_owned = true;
        for (size_t i = 0; i < v.arr_val.size(); ++i) {
            GmsCallArena elem_arena;
            elem_arena.reserve(1);
            GmsRValue elem_rv{};
            bool elem_owned = false;
            make_owned_rvalue(v.arr_val[i], elem_rv, elem_arena, elem_owned, depth + 1);
            GmsRValue set_args[3] = {out, GmsRValue{}, elem_rv};
            set_args[1].kind = kGmsValueReal;
            set_args[1].val  = static_cast<double>(i);
            GmsRValue dummy{};
            call_builtin_raw("array_set", dummy, 3, set_args);
            free_rvalue(dummy);
            if (elem_owned) free_rvalue(elem_rv);
        }
        return true;
    }
    out = arena.to_rvalue(v);
    return true;
}

std::optional<GMValue> GmsRuntime::call_builtin(std::string_view name, std::span<const GMValue> args) {
    GmsTRoutine fn = lookup_builtin(name);
    if (!fn) {
        return std::nullopt;
    }

    const bool use_owned_strings = (name != "string_copy") && can_free_rvalue();

    GmsCallArena arena;
    arena.reserve(args.size());

    std::vector<GmsRValue> raw_args;
    std::vector<size_t> owned_indices;
    raw_args.reserve(args.size());

    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if ((use_owned_strings && a.kind == GMValue::Kind::String) || a.kind == GMValue::Kind::Array) {
            GmsRValue owned{};
            bool is_owned = false;
            make_owned_rvalue(a, owned, arena, is_owned);
            raw_args.push_back(owned);
            if (is_owned) owned_indices.push_back(i);
        } else {
            raw_args.push_back(arena.to_rvalue(a));
        }
    }

    if (name == "instance_destroy" && args.empty() && !current_self_ptr()) {
        log_warn("GmsRuntime", "instance_destroy() called without an active self instance (use gm.with(id, () => gml.instance_destroy()) or pass an id)");
        return GMValue::make_real(0.0);
    }

    void* self_ptr = current_self_ptr();
    if (!self_ptr && name.starts_with("draw_sprite")) {
        // Modern GMS2 2024+ GetSpriteIndices(selfinst, ...) dereferences selfinst even when
        // an explicit sprite index and subimage are passed. Bind an active room instance so
        // draw_sprite* calls work safely inside hook_draw_gui / hook_draw_world as well.
        GmsRValue find_args[2]{};
        find_args[0].kind = kGmsValueReal;
        find_args[0].val  = -3.0; // all
        find_args[1].kind = kGmsValueReal;
        find_args[1].val  = 0.0;
        GmsRValue find_res{};
        if (call_builtin_raw("instance_find", find_res, 2, find_args)) {
            const int32_t inst_id = gms_rvalue_to_gmvalue(find_res).as_int32(-4);
            free_rvalue(find_res);
            if (inst_id >= 100000) {
                self_ptr = find_instance_ptr(inst_id);
            }
        }
        if (!self_ptr) {
            alignas(16) static uint8_t s_dummy_inst[0x400] = {};
            self_ptr = s_dummy_inst;
        }
    }

    GmsRValue res{};
    fn(res, self_ptr, current_other_ptr(), static_cast<int>(raw_args.size()),
       raw_args.empty() ? nullptr : raw_args.data());

    // Release our local reference to runner-owned string args:
    // - If callee only read it (e.g. draw_text): refCount drops 1 -> 0 and is freed immediately.
    // - If callee retained it (e.g. ds_map_add): refCount drops 2 -> 1 and stays safely alive.
    for (size_t idx : owned_indices) {
        free_rvalue(raw_args[idx]);
    }

    auto raw_cb = [this](const char* bname, GmsRValue& bout, int bargc, GmsRValue* bargs) {
        return call_builtin_raw(bname, bout, bargc, bargs);
    };
    GMValue converted = gms_rvalue_to_gmvalue(res, raw_cb);
    free_rvalue(res);
    return converted;
}

std::optional<GMValue> GmsRuntime::read_indexed_rvalue(GmsRValue& root, std::span<const int32_t> indices) {
    auto raw_cb = [this](const char* bname, GmsRValue& bout, int bargc, GmsRValue* bargs) {
        return call_builtin_raw(bname, bout, bargc, bargs);
    };

    if (indices.empty()) {
        return gms_rvalue_to_gmvalue(root, raw_cb);
    }
    if ((root.kind & kGmsMaskKindRValue) != kGmsValueArray) {
        return std::nullopt;
    }

    const bool legacy_2d = has_legacy_2d_arrays();
    if (indices.size() == 1) {
        const int32_t idx = indices[0];
        if (idx < 0 || idx >= get_array_length_1d(root)) return std::nullopt;
        GmsRValue get_args[2] = {root, GmsRValue{}};
        get_args[1].kind = kGmsValueReal;
        get_args[1].val  = static_cast<double>(idx);
        GmsRValue elem{};
        if (!call_builtin_raw("array_get", elem, 2, get_args)) return std::nullopt;
        GMValue out = gms_rvalue_to_gmvalue(elem, raw_cb);
        free_rvalue(elem);
        return out;
    }

    if (indices.size() == 2 && legacy_2d) {
        const int32_t row = indices[0];
        const int32_t col = indices[1];
        if (row < 0 || col < 0) return std::nullopt;

        GmsRValue arg_arr = root;
        GmsRValue h_res{};
        if (call_builtin_raw("array_height_2d", h_res, 1, &arg_arr)) {
            const int32_t h = static_cast<int32_t>(gms_rvalue_to_gmvalue(h_res).as_int64(0));
            free_rvalue(h_res);
            if (row >= h) return std::nullopt;
        }
        GmsRValue len2_args[2] = {root, GmsRValue{}};
        len2_args[1].kind = kGmsValueReal;
        len2_args[1].val  = static_cast<double>(row);
        GmsRValue w_res{};
        if (call_builtin_raw("array_length_2d", w_res, 2, len2_args)) {
            const int32_t w = static_cast<int32_t>(gms_rvalue_to_gmvalue(w_res).as_int64(0));
            free_rvalue(w_res);
            if (col >= w) return std::nullopt;
        }

        GmsRValue get2_args[3] = {root, GmsRValue{}, GmsRValue{}};
        get2_args[1].kind = kGmsValueReal;
        get2_args[1].val  = static_cast<double>(row);
        get2_args[2].kind = kGmsValueReal;
        get2_args[2].val  = static_cast<double>(col);
        GmsRValue elem{};
        if (!call_builtin_raw("array_get_2D", elem, 3, get2_args)) return std::nullopt;
        GMValue out = gms_rvalue_to_gmvalue(elem, raw_cb);
        free_rvalue(elem);
        return out;
    }

    if (legacy_2d && indices.size() > 2) {
        log_warn("GmsRuntime", "GMS1/GMS2.2 arrays support at most 2 dimensions (got " + std::to_string(indices.size()) + ")");
        return std::nullopt;
    }

    // Modern GMS2.3+ nested array traversal: root[i0][i1]...[ik]
    GmsRValue cur = root;
    bool owns_cur = false;
    for (int32_t idx : indices) {
        if ((cur.kind & kGmsMaskKindRValue) != kGmsValueArray || idx < 0 || idx >= get_array_length_1d(cur)) {
            if (owns_cur) free_rvalue(cur);
            return std::nullopt;
        }
        GmsRValue get_args[2] = {cur, GmsRValue{}};
        get_args[1].kind = kGmsValueReal;
        get_args[1].val  = static_cast<double>(idx);
        GmsRValue next{};
        const bool ok = call_builtin_raw("array_get", next, 2, get_args);
        if (owns_cur) free_rvalue(cur);
        if (!ok) return std::nullopt;
        cur      = next;
        owns_cur = true;
    }
    GMValue out = gms_rvalue_to_gmvalue(cur, raw_cb);
    if (owns_cur) free_rvalue(cur);
    return out;
}

bool GmsRuntime::write_indexed_var(bool is_global, int32_t inst_id, std::string_view name,
                                   const GMValue& value, std::span<const int32_t> indices) {
    // Pre-1.4.1772 GMS1 direct path: call internal Variable_Global_Set / Variable_Instance_Set with
    // arr_idx = INT32_MIN (scalars/arrays) or arr_idx = idx (1D/alarm), avoiding the buggy `push 0`
    // in old variable_global_get / variable_local_set wrappers.
    if (has_legacy_direct_vars()) {
        void* inst = nullptr;
        if (!is_global) {
            inst = find_instance_ptr(inst_id);
            if (!inst) return false;
        }

        if (indices.empty() && value.kind == GMValue::Kind::Array) {
            bool any_2d = false;
            for (const auto& elem : value.arr_val) {
                if (elem.kind == GMValue::Kind::Array) {
                    any_2d = true;
                    break;
                }
            }
            bool ok = true;
            if (any_2d) {
                for (size_t r = 0; r < value.arr_val.size() && ok; ++r) {
                    const auto& row = value.arr_val[r];
                    if (row.kind == GMValue::Kind::Array) {
                        for (size_t c = 0; c < row.arr_val.size() && ok; ++c) {
                            int32_t idx2[2] = {static_cast<int32_t>(r), static_cast<int32_t>(c)};
                            ok = write_indexed_var(is_global, inst_id, name, row.arr_val[c], idx2);
                        }
                    } else {
                        int32_t idx2[2] = {static_cast<int32_t>(r), 0};
                        ok = write_indexed_var(is_global, inst_id, name, row, idx2);
                    }
                }
            } else {
                for (size_t i = 0; i < value.arr_val.size() && ok; ++i) {
                    int32_t idx1[1] = {static_cast<int32_t>(i)};
                    ok = write_indexed_var(is_global, inst_id, name, value.arr_val[i], idx1);
                }
            }
            return ok;
        }

        auto vget_glob  = reinterpret_cast<bool (__cdecl*)(int32_t, int32_t, GmsRValue*)>(addrs_.var_global_get);
        auto vset_glob  = reinterpret_cast<bool (__cdecl*)(int32_t, int32_t, GmsRValue*)>(addrs_.var_global_set);
        auto vget_inst  = reinterpret_cast<bool (__cdecl*)(void*, int32_t, int32_t, GmsRValue*)>(addrs_.var_instance_get);
        auto vset_inst  = reinterpret_cast<bool (__cdecl*)(void*, int32_t, int32_t, GmsRValue*)>(addrs_.var_instance_set);

        const int32_t var_id = find_or_alloc_legacy_var_id(is_global, inst, name);
        if (var_id < 0) return false;

        GmsCallArena arena;
        arena.reserve(2);
        GmsRValue arg_val{};
        bool val_owned = false;
        make_owned_rvalue(value, arg_val, arena, val_owned);

        bool ok = false;
        if (indices.empty()) {
            ok = is_global ? vset_glob(var_id, INT32_MIN, &arg_val)
                           : vset_inst(inst, var_id, INT32_MIN, &arg_val);
        } else if (indices.size() == 1 && indices[0] >= 0 && indices[0] < 32000) {
            ok = is_global ? vset_glob(var_id, indices[0], &arg_val)
                           : vset_inst(inst, var_id, indices[0], &arg_val);
        } else if (indices.size() == 2 && indices[0] >= 0 && indices[1] >= 0) {
            // Ensure the variable holds an array (create via index 0 if not yet an array), then write via array_set_2D.
            GmsRValue root{};
            bool has_root = legacy_container_has_var(inst, var_id) &&
                            (is_global ? vget_glob(var_id, INT32_MIN, &root)
                                       : vget_inst(inst, var_id, INT32_MIN, &root));
            if (!has_root || (root.kind & kGmsMaskKindRValue) != kGmsValueArray) {
                free_rvalue(root);
                GmsRValue zero{};
                zero.kind = kGmsValueReal;
                zero.val  = 0.0;
                if (is_global) vset_glob(var_id, 0, &zero);
                else vset_inst(inst, var_id, 0, &zero);
                has_root = is_global ? vget_glob(var_id, INT32_MIN, &root)
                                     : vget_inst(inst, var_id, INT32_MIN, &root);
            }
            if (has_root && (root.kind & kGmsMaskKindRValue) == kGmsValueArray) {
                GmsRValue set2_args[4] = {root, GmsRValue{}, GmsRValue{}, arg_val};
                set2_args[1].kind = kGmsValueReal;
                set2_args[1].val  = static_cast<double>(indices[0]);
                set2_args[2].kind = kGmsValueReal;
                set2_args[2].val  = static_cast<double>(indices[1]);
                GmsRValue dummy{};
                ok = call_builtin_raw("array_set_2D", dummy, 4, set2_args);
                free_rvalue(dummy);
            }
            free_rvalue(root);
        }

        if (val_owned) free_rvalue(arg_val);
        return ok;
    }

    GmsCallArena arena;
    arena.reserve(3);

    GmsRValue arg_id{};
    arg_id.kind = kGmsValueReal;
    arg_id.val  = static_cast<double>(inst_id);
    GmsRValue arg_name = arena.to_rvalue(GMValue::make_string(std::string(name)));

    auto store_root = [&](GmsRValue& val_rv) -> bool {
        GmsRValue res{};
        bool ok = false;
        if (is_global) {
            GmsRValue args[2] = {arg_name, val_rv};
            ok = call_builtin_raw("variable_global_set", res, 2, args);
        } else {
            GmsRValue args[3] = {arg_id, arg_name, val_rv};
            ok = call_builtin_raw("variable_instance_set", res, 3, args);
        }
        free_rvalue(res);
        return ok;
    };

    GmsRValue arg_val{};
    bool val_owned = false;
    make_owned_rvalue(value, arg_val, arena, val_owned);

    if (indices.empty()) {
        const bool ok = store_root(arg_val);
        if (val_owned) free_rvalue(arg_val);
        return ok;
    }

    for (int32_t idx : indices) {
        if (idx < 0) {
            if (val_owned) free_rvalue(arg_val);
            return false;
        }
    }

    const bool legacy_2d = has_legacy_2d_arrays();
    if (legacy_2d && indices.size() > 2) {
        log_warn("GmsRuntime", "GMS1/GMS2.2 arrays support at most 2 dimensions (got " + std::to_string(indices.size()) + ")");
        if (val_owned) free_rvalue(arg_val);
        return false;
    }

    // Fetch existing array or auto-create a fresh engine array if the variable doesn't hold one yet.
    GmsRValue root{};
    if (is_global) {
        call_builtin_raw("variable_global_get", root, 1, &arg_name);
    } else {
        GmsRValue get_args[2] = {arg_id, arg_name};
        call_builtin_raw("variable_instance_get", root, 2, get_args);
    }

    bool need_store_root = false;
    if ((root.kind & kGmsMaskKindRValue) != kGmsValueArray) {
        free_rvalue(root);
        GmsRValue zero{};
        zero.kind = kGmsValueReal;
        zero.val  = 0.0;
        if (!call_builtin_raw("array_create", root, 1, &zero) ||
            (root.kind & kGmsMaskKindRValue) != kGmsValueArray) {
            free_rvalue(root);
            if (val_owned) free_rvalue(arg_val);
            return false;
        }
        need_store_root = true;
    }

    bool ok = false;
    if (indices.size() == 1) {
        GmsRValue set_args[3] = {root, GmsRValue{}, arg_val};
        set_args[1].kind = kGmsValueReal;
        set_args[1].val  = static_cast<double>(indices[0]);
        GmsRValue dummy{};
        ok = call_builtin_raw("array_set", dummy, 3, set_args);
        free_rvalue(dummy);
    } else if (indices.size() == 2 && legacy_2d) {
        GmsRValue set2_args[4] = {root, GmsRValue{}, GmsRValue{}, arg_val};
        set2_args[1].kind = kGmsValueReal;
        set2_args[1].val  = static_cast<double>(indices[0]);
        set2_args[2].kind = kGmsValueReal;
        set2_args[2].val  = static_cast<double>(indices[1]);
        GmsRValue dummy{};
        ok = call_builtin_raw("array_set_2D", dummy, 4, set2_args);
        free_rvalue(dummy);
    } else {
        // Modern GMS2.3+ nested array write, auto-creating missing intermediate rows.
        GmsRValue node = root;
        bool owns_node = false;
        ok = true;
        for (size_t d = 0; d + 1 < indices.size(); ++d) {
            const int32_t idx = indices[d];
            GmsRValue child{};
            bool has_child = false;
            if (idx < get_array_length_1d(node)) {
                GmsRValue get_args[2] = {node, GmsRValue{}};
                get_args[1].kind = kGmsValueReal;
                get_args[1].val  = static_cast<double>(idx);
                if (call_builtin_raw("array_get", child, 2, get_args) &&
                    (child.kind & kGmsMaskKindRValue) == kGmsValueArray) {
                    has_child = true;
                } else {
                    free_rvalue(child);
                }
            }
            if (!has_child) {
                GmsRValue zero{};
                zero.kind = kGmsValueReal;
                zero.val  = 0.0;
                if (!call_builtin_raw("array_create", child, 1, &zero) ||
                    (child.kind & kGmsMaskKindRValue) != kGmsValueArray) {
                    free_rvalue(child);
                    ok = false;
                    break;
                }
                GmsRValue link_args[3] = {node, GmsRValue{}, child};
                link_args[1].kind = kGmsValueReal;
                link_args[1].val  = static_cast<double>(idx);
                GmsRValue dummy{};
                const bool linked = call_builtin_raw("array_set", dummy, 3, link_args);
                free_rvalue(dummy);
                if (!linked) {
                    free_rvalue(child);
                    ok = false;
                    break;
                }
            }
            if (owns_node) free_rvalue(node);
            node      = child;
            owns_node = true;
        }
        if (ok) {
            GmsRValue set_args[3] = {node, GmsRValue{}, arg_val};
            set_args[1].kind = kGmsValueReal;
            set_args[1].val  = static_cast<double>(indices.back());
            GmsRValue dummy{};
            ok = call_builtin_raw("array_set", dummy, 3, set_args);
            free_rvalue(dummy);
        }
        if (owns_node) free_rvalue(node);
    }

    if (ok && need_store_root) {
        ok = store_root(root);
    }

    free_rvalue(root);
    if (val_owned) free_rvalue(arg_val);
    return ok;
}

std::optional<GMValue> GmsRuntime::get_global_var(std::string_view name, std::span<const int32_t> indices) {
    if (has_legacy_direct_vars()) {
        const int32_t var_id = find_legacy_var_id_readonly(true, name);
        if (var_id < 10000 || !legacy_container_has_var(nullptr, var_id)) {
            return std::nullopt;
        }
        auto vget_glob = reinterpret_cast<bool (__cdecl*)(int32_t, int32_t, GmsRValue*)>(addrs_.var_global_get);
        GmsRValue res{};
        if (!vget_glob(var_id, INT32_MIN, &res)) {
            free_rvalue(res);
            return std::nullopt;
        }
        const int32_t rk = res.kind & kGmsMaskKindRValue;
        if (rk == kGmsValueUndefined || rk == kGmsValueUnset) {
            free_rvalue(res);
            return std::nullopt;
        }
        auto out = read_indexed_rvalue(res, indices);
        free_rvalue(res);
        return out;
    }

    // Strictly query `global.<name>` via variable_global_get.
    GmsCallArena arena;
    arena.reserve(1);

    GmsRValue arg_name = arena.to_rvalue(GMValue::make_string(std::string(name)));
    GmsRValue res{};
    if (!call_builtin_raw("variable_global_get", res, 1, &arg_name)) {
        return std::nullopt;
    }
    if ((res.kind & kGmsMaskKindRValue) == kGmsValueUndefined) {
        free_rvalue(res);
        return std::nullopt;
    }

    auto out = read_indexed_rvalue(res, indices);
    free_rvalue(res);
    return out;
}

bool GmsRuntime::set_global_var(std::string_view name, const GMValue& value, std::span<const int32_t> indices) {
    return write_indexed_var(true, -1, name, value, indices);
}

std::optional<GMValue> GmsRuntime::get_builtin_var(std::string_view name, int32_t array_index) {
    BuiltinVarEntry entry{};
    {
        std::lock_guard lock(builtins_mutex_);
        auto it = builtin_vars_.find(std::string(name));
        if (it == builtin_vars_.end() || !it->second.get_fn) {
            return std::nullopt;
        }
        entry = it->second;
    }

    GmsRValue bres{};
    const int32_t arr_arg = (array_index >= 0) ? array_index : INT32_MIN;
    if (!entry.get_fn(nullptr, arr_arg, &bres)) {
        free_rvalue(bres);
        return std::nullopt;
    }
    if ((bres.kind & kGmsMaskKindRValue) == kGmsValueUndefined) {
        free_rvalue(bres);
        return std::nullopt;
    }

    auto raw_cb = [this](const char* bname, GmsRValue& bout, int bargc, GmsRValue* bargs) {
        return call_builtin_raw(bname, bout, bargc, bargs);
    };
    GMValue out = gms_rvalue_to_gmvalue(bres, raw_cb);
    free_rvalue(bres);
    return out;
}

bool GmsRuntime::set_builtin_var(std::string_view name, const GMValue& value, int32_t array_index) {
    BuiltinVarEntry entry{};
    {
        std::lock_guard lock(builtins_mutex_);
        auto it = builtin_vars_.find(std::string(name));
        if (it == builtin_vars_.end() || !it->second.set_fn || !it->second.can_write) {
            return false;
        }
        entry = it->second;
    }

    GmsCallArena arena;
    arena.reserve(2);
    GmsRValue arg_val{};
    bool owned = false;
    make_owned_rvalue(value, arg_val, arena, owned);

    const int32_t arr_arg = (array_index >= 0) ? array_index : INT32_MIN;
    const bool ok = entry.set_fn(nullptr, arr_arg, &arg_val);
    if (owned) {
        free_rvalue(arg_val);
    }
    return ok;
}

std::optional<GMValue> GmsRuntime::get_instance_var(int32_t inst_id, std::string_view name,
                                                     std::span<const int32_t> indices) {
    GmsCallArena arena;
    arena.reserve(2);

    if (has_builtin("variable_instance_get")) {
        GmsRValue args[2];
        args[0].kind = kGmsValueReal;
        args[0].val  = static_cast<double>(inst_id);
        args[1]      = arena.to_rvalue(GMValue::make_string(std::string(name)));

        GmsRValue res{};
        if (!call_builtin_raw("variable_instance_get", res, 2, args)) {
            return std::nullopt;
        }
        if ((res.kind & kGmsMaskKindRValue) == kGmsValueUndefined) {
            free_rvalue(res);
            return std::nullopt;
        }

        auto out = read_indexed_rvalue(res, indices);
        free_rvalue(res);
        return out;
    }

    // Pre-1.4.1772 GMS1 fallback: invoke internal Variable_Instance_Get directly with INT32_MIN
    // (or array index for built-in indexed vars like alarm[0..11]).
    if (!has_legacy_direct_vars()) {
        return std::nullopt;
    }
    void* inst = find_instance_ptr(inst_id);
    if (!inst) return std::nullopt;

    const int32_t var_id = find_legacy_var_id_readonly(false, name);
    if (var_id < 0 || !legacy_container_has_var(inst, var_id)) {
        return std::nullopt;
    }

    auto vget_inst = reinterpret_cast<bool (__cdecl*)(void*, int32_t, int32_t, GmsRValue*)>(addrs_.var_instance_get);
    if (var_id < 10000 && indices.size() == 1 && indices[0] >= 0) {
        GmsRValue ares{};
        if (!vget_inst(inst, var_id, indices[0], &ares)) {
            free_rvalue(ares);
            return std::nullopt;
        }
        const int32_t rk = ares.kind & kGmsMaskKindRValue;
        if (rk == kGmsValueUndefined || rk == kGmsValueUnset) {
            free_rvalue(ares);
            return std::nullopt;
        }
        auto raw_cb = [this](const char* bname, GmsRValue& bout, int bargc, GmsRValue* bargs) {
            return call_builtin_raw(bname, bout, bargc, bargs);
        };
        GMValue out = gms_rvalue_to_gmvalue(ares, raw_cb);
        free_rvalue(ares);
        return out;
    }

    GmsRValue res{};
    if (!vget_inst(inst, var_id, INT32_MIN, &res)) {
        free_rvalue(res);
        return std::nullopt;
    }
    const int32_t rk = res.kind & kGmsMaskKindRValue;
    if (rk == kGmsValueUndefined || rk == kGmsValueUnset) {
        free_rvalue(res);
        return std::nullopt;
    }

    auto out = read_indexed_rvalue(res, indices);
    free_rvalue(res);
    return out;
}

bool GmsRuntime::set_instance_var(int32_t inst_id, std::string_view name, const GMValue& value,
                                  std::span<const int32_t> indices) {
    return write_indexed_var(false, inst_id, name, value, indices);
}

std::vector<std::string> GmsRuntime::get_instance_var_names(int32_t inst_id) {
    std::vector<std::string> names;
    if (has_builtin("variable_instance_get_names")) {
        GMValue arg = GMValue::make_real(static_cast<double>(inst_id));
        auto res = call_builtin("variable_instance_get_names", std::span(&arg, 1));
        if (res && res->kind == GMValue::Kind::Array) {
            names.reserve(res->arr_val.size());
            for (const auto& item : res->arr_val) {
                if (item.is_string() && !item.str_val.empty()) {
                    names.push_back(item.str_val);
                }
            }
        }
        std::sort(names.begin(), names.end());
        return names;
    }

#ifndef _WIN64
    // Pre-1.4.1772 GMS1: enumerate custom variable slots directly from CInstance's m_yyvarsMap.
    const uintptr_t names_arr_addr = addrs_.inst_var_names_array_addr ? addrs_.inst_var_names_array_addr : addrs_.var_names_array_addr;
    const uintptr_t names_cnt_addr = addrs_.inst_var_names_count_addr ? addrs_.inst_var_names_count_addr : addrs_.var_names_count_addr;
    if (names_arr_addr && names_cnt_addr && addrs_.legacy_inst_map_kind != 0) {
        void* inst = find_instance_ptr(inst_id);
        const char* const* var_names = *reinterpret_cast<const char* const* const*>(names_arr_addr);
        const int32_t var_count      = *reinterpret_cast<const int32_t*>(names_cnt_addr);
        if (inst) {
            const auto* inst_bytes = static_cast<const uint8_t*>(inst);
            auto push_slot = [&](int32_t slot) {
                if (var_names && slot >= 0 && slot < var_count) {
                    const char* vn = var_names[slot];
                    if (vn && reinterpret_cast<uintptr_t>(vn) > 0x10000 && vn[0] != '\0') {
                        names.emplace_back(vn);
                        return;
                    }
                }
                std::lock_guard lock(builtins_mutex_);
                if (auto it = legacy_mod_inst_names_.find(slot); it != legacy_mod_inst_names_.end()) {
                    names.push_back(it->second);
                }
            };

            if (addrs_.legacy_inst_map_kind == 1 && addrs_.legacy_inst_map_offset >= 0) {
                // 2015 GMS1: 64-bucket chained hash map at [inst + offset]; node { next@+0, ..., var_id@+0x18 }.
                const auto* map = *reinterpret_cast<const uint8_t* const*>(inst_bytes + addrs_.legacy_inst_map_offset);
                if (map) {
                    for (int b = 0; b < 64; ++b) {
                        const auto* node = *reinterpret_cast<const uint8_t* const*>(map + 4 + b * 4);
                        for (int guard = 0; node && guard < 1024; ++guard) {
                            const int32_t var_id = *reinterpret_cast<const int32_t*>(node + 0x18);
                            if (var_id >= 100000) push_slot(var_id - 100000);
                            node = *reinterpret_cast<const uint8_t* const*>(node + 0);
                        }
                    }
                }
            } else if (addrs_.legacy_inst_map_kind == 2 && addrs_.legacy_inst_map_offset >= 0) {
                // 2016 GMS1: check flat m_yyvars ([inst+4]), Robin-Hood open_map ([inst+0x34]), and chained map ([inst+0x18]).
                const auto* flat_vars = *reinterpret_cast<const GmsRValue* const*>(inst_bytes + 4);
                const auto* open_map  = *reinterpret_cast<const uint8_t* const*>(inst_bytes + addrs_.legacy_inst_map_offset);
                if (flat_vars && var_names && var_count > 0 && var_count <= 200000) {
                    for (int32_t s = 0; s < var_count; ++s) {
                        const int32_t k = flat_vars[s].kind & kGmsMaskKindRValue;
                        if (k != kGmsValueUnset && k != kGmsValueUndefined) {
                            push_slot(s);
                        }
                    }
                } else if (open_map) {
                    const int32_t cap = *reinterpret_cast<const int32_t*>(open_map + 0);
                    const auto* slots = *reinterpret_cast<const uint8_t* const*>(open_map + 0x10);
                    if (slots && cap > 0 && cap <= 65536) {
                        for (int32_t s = 0; s < cap; ++s) {
                            const uint32_t hash = *reinterpret_cast<const uint32_t*>(slots + static_cast<size_t>(s) * 12u + 8u);
                            if (hash != 0) {
                                const int32_t slot = *reinterpret_cast<const int32_t*>(slots + static_cast<size_t>(s) * 12u + 0u);
                                push_slot(slot);
                            }
                        }
                    }
                } else if (*reinterpret_cast<const uint32_t*>(inst_bytes + 0x10) == 0) {
                    const auto* cmap = *reinterpret_cast<const uint8_t* const*>(inst_bytes + 0x18);
                    if (cmap) {
                        for (int b = 0; b < 64; ++b) {
                            const auto* node = *reinterpret_cast<const uint8_t* const*>(cmap + 4 + b * 4);
                            for (int guard = 0; node && guard < 1024; ++guard) {
                                const int32_t var_id = *reinterpret_cast<const int32_t*>(node + 8);
                                if (var_id >= 100000) push_slot(var_id - 100000);
                                node = *reinterpret_cast<const uint8_t* const*>(node + 0);
                            }
                        }
                    }
                }
            }
        }
    }
#endif

    std::sort(names.begin(), names.end());
    names.erase(std::unique(names.begin(), names.end()), names.end());
    return names;
}

void GmsRuntime::resolve_instance_lookup() {
    if (instance_lookup_resolved_) return;
    instance_lookup_resolved_ = true;

    GmsTRoutine fn = lookup_builtin("variable_instance_get_names");
#ifdef _WIN64
    if (!fn) return;
    const auto* code = reinterpret_cast<const uint8_t*>(fn);
    // Modern GMS2 x64: F_VariableInstanceGetNames calls WithObjIterator::ctor, which checks
    // `cmp <reg32>, 100000 (81 F8..FF A0 86 01 00); jge +rel` and either calls `FindInstance(int32_t)`
    // or inlines the x64 CInstance CHash<CInstance> table lookup (`mask` at buckets + 8).
    MemScanner scanner(GetModuleHandleW(nullptr));
    for (size_t i = 0; i + 5 <= 0x90; ++i) {
        if (code[i] != 0xE8) continue;
        auto ctor = MemScanner::decode_rel32_branch(reinterpret_cast<uintptr_t>(code + i));
        if (!ctor || !scanner.is_in_exec_section(*ctor) || !scanner.is_in_exec_section(*ctor + 0x100)) continue;
        const auto* cb = reinterpret_cast<const uint8_t*>(*ctor);
        for (size_t j = 0; j + 12 <= 0x100; ++j) {
            if (cb[j] == 0x81 && (cb[j + 1] & 0xF8) == 0xF8 &&
                cb[j + 2] == 0xA0 && cb[j + 3] == 0x86 && cb[j + 4] == 0x01 && cb[j + 5] == 0x00) {
                uintptr_t branch_target = 0;
                if (cb[j + 6] == 0x7D) {
                    const int8_t rel8 = static_cast<int8_t>(cb[j + 7]);
                    branch_target = *ctor + j + 8 + rel8;
                } else if (cb[j + 6] == 0x0F && cb[j + 7] == 0x8D) {
                    int32_t rel32 = 0;
                    std::memcpy(&rel32, cb + j + 8, sizeof(rel32));
                    branch_target = *ctor + j + 12 + rel32;
                }
                if (branch_target && scanner.is_in_exec_section(branch_target) &&
                    scanner.is_in_exec_section(branch_target + 24)) {
                    const auto* bt = reinterpret_cast<const uint8_t*>(branch_target);
                    // Variant 1: direct `call FindInstance` within 16 bytes.
                    for (size_t k = 0; k + 5 <= 16; ++k) {
                        if (bt[k] == 0xE8) {
                            auto find_fn = MemScanner::decode_rel32_branch(branch_target + k);
                            if (find_fn && scanner.is_in_exec_section(*find_fn)) {
                                find_instance_fn_ = *find_fn;
                                log_info("GmsRuntime", "Resolved x64 FindInstance at " +
                                                       [&] { char b[32]; std::snprintf(b, sizeof(b), "0x%llX", static_cast<unsigned long long>(find_instance_fn_)); return std::string(b); }());
                                return;
                            }
                        }
                    }
                    // Variant 2 (e.g. GMS2 YYC x64): inlined CHash<CInstance> lookup loading two adjacent
                    // RIP-relative globals `buckets` (qword @ A) and `mask` (dword @ A+8).
                    std::vector<uintptr_t> rip_loads;
                    for (size_t k = 0; k + 7 <= 24; ++k) {
                        if ((bt[k] == 0x48 || bt[k] == 0x4C) &&
                            (bt[k + 1] == 0x63 || bt[k + 1] == 0x8B) &&
                            (bt[k + 2] & 0xC7) == 0x05) {
                            int32_t disp = 0;
                            std::memcpy(&disp, bt + k + 3, sizeof(disp));
                            uintptr_t tgt = (branch_target + k + 7) + static_cast<intptr_t>(disp);
                            if (scanner.is_in_module(tgt)) {
                                rip_loads.push_back(tgt);
                            }
                        }
                    }
                    for (size_t a = 0; a + 1 < rip_loads.size(); ++a) {
                        if (rip_loads[a] == rip_loads[a + 1] + 8) {
                            instance_hash_buckets_addr_ = rip_loads[a + 1];
                            instance_hash_mask_addr_    = rip_loads[a];
                        } else if (rip_loads[a + 1] == rip_loads[a] + 8) {
                            instance_hash_buckets_addr_ = rip_loads[a];
                            instance_hash_mask_addr_    = rip_loads[a + 1];
                        }
                        if (instance_hash_buckets_addr_ && instance_hash_mask_addr_) {
                            char buf[80];
                            std::snprintf(buf, sizeof(buf), "buckets=0x%llX mask=0x%llX",
                                          static_cast<unsigned long long>(instance_hash_buckets_addr_),
                                          static_cast<unsigned long long>(instance_hash_mask_addr_));
                            log_info("GmsRuntime", std::string("Resolved x64 CInstance hash table: ") + buf);
                            return;
                        }
                    }
                }
            }
        }
    }
#else
    // Path A (2018 GMS1 & GMS2.2 x86): F_VariableInstanceGetNames inlines CInstance::s_pInstanceHash lookup.
    if (fn) {
        const auto* code = reinterpret_cast<const uint8_t*>(fn);
        struct AbsLoad {
            size_t   off;
            uint32_t addr;
        };
        std::vector<AbsLoad> loads;
        for (size_t i = 0; i + 6 <= 0x90; ++i) {
            if (code[i] == 0xA1) {
                uint32_t a = 0;
                std::memcpy(&a, code + i + 1, sizeof(a));
                loads.push_back(AbsLoad{i, a});
            } else if (code[i] == 0x8B && (code[i + 1] & 0xC7) == 0x05) {
                uint32_t a = 0;
                std::memcpy(&a, code + i + 2, sizeof(a));
                loads.push_back(AbsLoad{i, a});
            }
        }
        for (size_t i = 0; i + 1 < loads.size(); ++i) {
            const auto& a = loads[i];
            const auto& b = loads[i + 1];
            if (b.off - a.off > 16) continue;
            uint32_t buckets = 0, mask = 0;
            if (a.addr == b.addr + 4) {
                mask = a.addr;
                buckets = b.addr;
            } else if (b.addr == a.addr + 4) {
                buckets = a.addr;
                mask = b.addr;
            } else {
                continue;
            }
            bool has_and = false;
            for (size_t k = b.off + 5; k < b.off + 20 && k < 0x90; ++k) {
                if (code[k] == 0x23) {
                    has_and = true;
                    break;
                }
            }
            if (has_and) {
                instance_hash_buckets_addr_ = buckets;
                instance_hash_mask_addr_    = mask;
                char buf[64];
                std::snprintf(buf, sizeof(buf), "buckets=0x%X mask=0x%X", buckets, mask);
                log_info("GmsRuntime", std::string("Resolved x86 CInstance hash table: ") + buf);
                return;
            }
        }
    }

    // Path B (Universal x86 GMS1 fallback: 2015 / 2016 / 2018):
    // F_InstanceExists -> Instance_Exists -> `cmp reg, 100000 (81 F8..FF A0 86 01 00); ... jge <tgt>` -> `call FindInstance`.
    if (GmsTRoutine ie_fn = lookup_builtin("instance_exists")) {
        MemScanner scanner(GetModuleHandleW(nullptr));
        const uintptr_t ie_va = reinterpret_cast<uintptr_t>(ie_fn);
        const auto* ib = reinterpret_cast<const uint8_t*>(ie_va);
        uintptr_t inner = 0;
        for (size_t i = 0; i + 5 <= 0x40 && scanner.is_in_exec_section(ie_va + i + 5); ++i) {
            if (ib[i] == 0xC3) break;
            if (ib[i] == 0xE8) {
                auto tgt = MemScanner::decode_rel32_branch(ie_va + i);
                if (tgt && scanner.is_in_exec_section(*tgt)) {
                    inner = *tgt;
                    i += 4;
                }
            }
        }
        if (inner && scanner.is_in_exec_section(inner + 0xA0)) {
            const auto* cb = reinterpret_cast<const uint8_t*>(inner);
            for (size_t j = 0; j + 12 <= 0xB0 && scanner.is_in_exec_section(inner + j + 12); ++j) {
                if (cb[j] == 0x81 && (cb[j + 1] & 0xF8) == 0xF8 &&
                    cb[j + 2] == 0xA0 && cb[j + 3] == 0x86 && cb[j + 4] == 0x01 && cb[j + 5] == 0x00) {
                    uintptr_t branch_target = 0;
                    for (size_t k = j + 6; k + 2 <= j + 12; ++k) {
                        if (cb[k] == 0x7D) {
                            branch_target = inner + k + 2 + static_cast<int8_t>(cb[k + 1]);
                            break;
                        }
                        if (cb[k] == 0x0F && cb[k + 1] == 0x8D && k + 6 <= j + 16) {
                            int32_t rel32 = 0;
                            std::memcpy(&rel32, cb + k + 2, sizeof(rel32));
                            branch_target = inner + k + 6 + rel32;
                            break;
                        }
                    }
                    if (branch_target && scanner.is_in_exec_section(branch_target + 8)) {
                        const auto* bt = reinterpret_cast<const uint8_t*>(branch_target);
                        for (size_t m = 0; m + 5 <= 12; ++m) {
                            if (bt[m] == 0xE8) {
                                auto find_fn = MemScanner::decode_rel32_branch(branch_target + m);
                                if (find_fn && scanner.is_in_exec_section(*find_fn)) {
                                    find_instance_fn_ = *find_fn;
                                    char buf[64];
                                    std::snprintf(buf, sizeof(buf), "0x%X", static_cast<uint32_t>(find_instance_fn_));
                                    log_info("GmsRuntime", std::string("Resolved x86 FindInstance via instance_exists at ") + buf);
                                    return;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
#endif
}

void* GmsRuntime::find_instance_ptr(int32_t inst_id) {
    if (inst_id < 100000) return nullptr;
    resolve_instance_lookup();

    if (find_instance_fn_) {
        auto fn = reinterpret_cast<void* (__cdecl*)(int32_t)>(find_instance_fn_);
        return fn(inst_id);
    }
    if (instance_hash_buckets_addr_ && instance_hash_mask_addr_) {
        const uint32_t mask = *reinterpret_cast<const uint32_t*>(instance_hash_mask_addr_);
        const auto* buckets = *reinterpret_cast<const uint8_t* const*>(instance_hash_buckets_addr_);
        if (!buckets) return nullptr;
        // Bucket stride is 2*sizeof(uintptr_t) (head pointer at +0);
        // node layout: x86 { prev@+0, next@+4, id@+8, inst@+12 }, x64 { prev@+0, next@+8, id@+16, inst@+24 }.
        constexpr size_t kBucketStride = sizeof(uintptr_t) * 2u;
        constexpr size_t kOffNext      = sizeof(uintptr_t);
        constexpr size_t kOffId        = sizeof(uintptr_t) * 2u;
        constexpr size_t kOffInst      = sizeof(uintptr_t) * 3u;
        const auto* node = *reinterpret_cast<const uint8_t* const*>(
            buckets + static_cast<size_t>(static_cast<uint32_t>(inst_id) & mask) * kBucketStride);
        for (int guard = 0; node && guard < 4096; ++guard) {
            if (*reinterpret_cast<const int32_t*>(node + kOffId) == inst_id) {
                return *reinterpret_cast<void* const*>(node + kOffInst);
            }
            node = *reinterpret_cast<const uint8_t* const*>(node + kOffNext);
        }
    }
    return nullptr;
}

std::optional<double> GmsRuntime::get_draw_font() {
    if (auto v = IGMRuntime::get_draw_font()) return v;
    if (addrs_.draw_font_addr) {
        return static_cast<double>(*reinterpret_cast<const int32_t*>(addrs_.draw_font_addr));
    }
    return std::nullopt;
}

std::optional<double> GmsRuntime::get_draw_halign() {
    if (auto v = IGMRuntime::get_draw_halign()) return v;
    if (addrs_.draw_halign_addr) {
        return static_cast<double>(*reinterpret_cast<const int32_t*>(addrs_.draw_halign_addr));
    }
    return std::nullopt;
}

std::optional<double> GmsRuntime::get_draw_valign() {
    if (auto v = IGMRuntime::get_draw_valign()) return v;
    if (addrs_.draw_valign_addr) {
        return static_cast<double>(*reinterpret_cast<const int32_t*>(addrs_.draw_valign_addr));
    }
    return std::nullopt;
}

std::vector<std::string> GmsRuntime::list_yyc_functions() const {
    std::vector<std::string> out;
    out.reserve(addrs_.yyc_funcs.size());
    for (const auto& e : addrs_.yyc_funcs) {
        out.push_back(e.name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace gmml
