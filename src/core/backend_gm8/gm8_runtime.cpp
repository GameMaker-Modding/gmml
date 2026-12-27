#include "core/backend_gm8/gm8_runtime.h"

#include "common/log.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <utility>

namespace gmml {

namespace {

thread_local uint64_t t_gm8_builtin_reenter_mask = 0;

// Shared Delphi TRoutine detour body.
// Entered via `push N; jmp gm8_builtin_detour_common` from gm8_builtin_detour_N.
// On entry: [esp+0]=slot_idx, [esp+4]=retaddr, [esp+8]=out_result, [esp+12]=high_idx, [esp+16]=args_ptr
// Registers: EAX=inst, EDX=other, ECX=argc.
__declspec(naked) void gm8_builtin_detour_common() {
    __asm {
        push ebp
        mov  ebp, esp
        push ebx
        push esi
        push edi
        push dword ptr [ebp + 20]   // args_ptr
        push dword ptr [ebp + 16]   // high_idx
        push dword ptr [ebp + 12]   // out_result
        push ecx                    // argc
        push edx                    // other
        push eax                    // inst
        push dword ptr [ebp + 4]    // slot_idx
        call Gm8Runtime::dispatch_builtin_detour
        add  esp, 28
        pop  edi
        pop  esi
        pop  ebx
        pop  ebp
        add  esp, 4                 // discard slot_idx
        ret  12                     // Delphi callee-cleanup for 3 stack args
    }
}

#define GM8_DEFINE_BUILTIN_THUNK(N)                   \
    __declspec(naked) void gm8_builtin_detour_##N() { \
        __asm push N                                  \
        __asm jmp  gm8_builtin_detour_common          \
    }

#define GM8_DEFINE_8_THUNKS(B0,B1,B2,B3,B4,B5,B6,B7) \
    GM8_DEFINE_BUILTIN_THUNK(B0) GM8_DEFINE_BUILTIN_THUNK(B1) \
    GM8_DEFINE_BUILTIN_THUNK(B2) GM8_DEFINE_BUILTIN_THUNK(B3) \
    GM8_DEFINE_BUILTIN_THUNK(B4) GM8_DEFINE_BUILTIN_THUNK(B5) \
    GM8_DEFINE_BUILTIN_THUNK(B6) GM8_DEFINE_BUILTIN_THUNK(B7)

GM8_DEFINE_8_THUNKS(0, 1, 2, 3, 4, 5, 6, 7)
GM8_DEFINE_8_THUNKS(8, 9, 10, 11, 12, 13, 14, 15)
GM8_DEFINE_8_THUNKS(16, 17, 18, 19, 20, 21, 22, 23)
GM8_DEFINE_8_THUNKS(24, 25, 26, 27, 28, 29, 30, 31)
GM8_DEFINE_8_THUNKS(32, 33, 34, 35, 36, 37, 38, 39)
GM8_DEFINE_8_THUNKS(40, 41, 42, 43, 44, 45, 46, 47)
GM8_DEFINE_8_THUNKS(48, 49, 50, 51, 52, 53, 54, 55)
GM8_DEFINE_8_THUNKS(56, 57, 58, 59, 60, 61, 62, 63)

#define GM8_THUNK_PTRS_8(B0,B1,B2,B3,B4,B5,B6,B7) \
    reinterpret_cast<void*>(&gm8_builtin_detour_##B0), reinterpret_cast<void*>(&gm8_builtin_detour_##B1), \
    reinterpret_cast<void*>(&gm8_builtin_detour_##B2), reinterpret_cast<void*>(&gm8_builtin_detour_##B3), \
    reinterpret_cast<void*>(&gm8_builtin_detour_##B4), reinterpret_cast<void*>(&gm8_builtin_detour_##B5), \
    reinterpret_cast<void*>(&gm8_builtin_detour_##B6), reinterpret_cast<void*>(&gm8_builtin_detour_##B7)

const std::array<void*, 64> kGm8BuiltinDetours = {
    GM8_THUNK_PTRS_8(0, 1, 2, 3, 4, 5, 6, 7),
    GM8_THUNK_PTRS_8(8, 9, 10, 11, 12, 13, 14, 15),
    GM8_THUNK_PTRS_8(16, 17, 18, 19, 20, 21, 22, 23),
    GM8_THUNK_PTRS_8(24, 25, 26, 27, 28, 29, 30, 31),
    GM8_THUNK_PTRS_8(32, 33, 34, 35, 36, 37, 38, 39),
    GM8_THUNK_PTRS_8(40, 41, 42, 43, 44, 45, 46, 47),
    GM8_THUNK_PTRS_8(48, 49, 50, 51, 52, 53, 54, 55),
    GM8_THUNK_PTRS_8(56, 57, 58, 59, 60, 61, 62, 63),
};

#undef GM8_THUNK_PTRS_8
#undef GM8_DEFINE_8_THUNKS
#undef GM8_DEFINE_BUILTIN_THUNK

} // namespace

Gm8Runtime* Gm8Runtime::s_instance_ = nullptr;

Gm8Runtime::Gm8Runtime(GMRuntimeKind kind)
    : kind_(kind), unicode_strings_(kind == GMRuntimeKind::GM81) {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    exe_name_ = wide_to_utf8(std::filesystem::path(path).filename().wstring());
}

Gm8Runtime::~Gm8Runtime() {
    shutdown();
}

bool Gm8Runtime::initialize(RuntimeCallbacks callbacks) {
    callbacks_  = std::move(callbacks);
    s_instance_ = this;

    MemScanner scanner(GetModuleHandleW(nullptr));
    addrs_ = resolve_gm8_addresses(scanner, unicode_strings_);

    if (addrs_.function_add) {
        // Use MidHook at Function_Add entry to read Delphi register args (EAX=name, EDX=routine, ECX=argc)
        // safely without touching Delphi's register calling convention.
        auto h = safetyhook::MidHook::create(
            reinterpret_cast<void*>(addrs_.function_add),
            &Gm8Runtime::hook_function_add_mid);
        if (h) {
            function_add_hook_ = std::move(*h);
            log_info("Gm8Runtime", "Hooked Delphi Function_Add via MidHook");
        } else {
            log_warn("Gm8Runtime", "Failed to MidHook Delphi Function_Add");
        }
    }

    if (addrs_.do_a_step) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.do_a_step),
            reinterpret_cast<void*>(&Gm8Runtime::hook_do_a_step));
        if (h) {
            do_a_step_hook_ = std::move(*h);
            log_info("Gm8Runtime", "Hooked GM8 DoAStep");
        } else {
            log_warn("Gm8Runtime", "Failed to hook GM8 DoAStep");
        }
    }

    if (addrs_.draw_room) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.draw_room),
            reinterpret_cast<void*>(&Gm8Runtime::hook_draw_room));
        if (h) {
            draw_room_hook_ = std::move(*h);
            log_info("Gm8Runtime", "Hooked GM8 Draw_Room");
        } else {
            log_warn("Gm8Runtime", "Failed to hook GM8 Draw_Room");
        }
    }

    if (addrs_.draw_the_room) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.draw_the_room),
            reinterpret_cast<void*>(&Gm8Runtime::hook_draw_the_room_naked));
        if (h) {
            draw_the_room_hook_ = std::move(*h);
            log_info("Gm8Runtime", "Hooked GM8 DrawTheRoom");
        } else {
            log_warn("Gm8Runtime", "Failed to hook GM8 DrawTheRoom");
        }
    }

    if (addrs_.perform_event_object) {
        auto h = safetyhook::InlineHook::create(
            reinterpret_cast<void*>(addrs_.perform_event_object),
            reinterpret_cast<void*>(&Gm8Runtime::hook_perform_event_naked));
        if (h) {
            perform_event_hook_ = std::move(*h);
            log_info("Gm8Runtime", "Hooked GM8 Perform_Event_Object");
        } else {
            log_warn("Gm8Runtime", "Failed to hook GM8 Perform_Event_Object");
        }
    }

    return do_a_step_hook_.enabled() || draw_room_hook_.enabled();
}

void Gm8Runtime::shutdown() {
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

RuntimeInfo Gm8Runtime::get_info() const {
    RuntimeInfo info;
    info.kind              = kind_;
    info.arch              = PeArch::X86;
    info.exe_name          = exe_name_;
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

void Gm8Runtime::hook_function_add_mid(SafetyHookContext& ctx) {
    Gm8Runtime* self = s_instance_;
    if (!self) return;

    const void* name_ptr = reinterpret_cast<const void*>(static_cast<uintptr_t>(ctx.eax));
    const uintptr_t func = static_cast<uintptr_t>(ctx.edx);
    if (!name_ptr || !func) return;

    std::string name = gm8_read_delphi_string(name_ptr, self->unicode_strings_);
    if (!name.empty()) {
        std::lock_guard lock(self->builtins_mutex_);
        self->builtins_[name] = func;
    }
}

void __cdecl Gm8Runtime::hook_do_a_step() {
    Gm8Runtime* self = s_instance_;
    if (!self) return;

    self->game_loop_active_.store(true);

    if (self->callbacks_.on_step_pre) {
        self->callbacks_.on_step_pre();
    }

    self->do_a_step_hook_.ccall<void>();

    if (self->callbacks_.on_step_post) {
        self->callbacks_.on_step_post();
    }
}

void __cdecl Gm8Runtime::hook_draw_room() {
    Gm8Runtime* self = s_instance_;
    if (!self) return;

    self->draw_room_hook_.ccall<void>();

    // Right after Draw_Room completes in GM8, D3D8 frame is open and viewport is set to screen region.
    if (self->callbacks_.on_draw_gui) {
        self->callbacks_.on_draw_gui();
    }
}

__declspec(naked) void Gm8Runtime::hook_draw_the_room_naked() {
    __asm {
        push eax
        call Gm8Runtime::hook_draw_the_room_c
        add  esp, 4
        ret
    }
}

void __cdecl Gm8Runtime::hook_draw_the_room_c(void* rect_ptr) {
    Gm8Runtime* self = s_instance_;
    if (!self) return;

    const uintptr_t orig = self->draw_the_room_hook_.trampoline().address();
    if (orig) {
        __asm {
            mov  eax, rect_ptr
            call orig
        }
    }

    // Active view's D3D8 viewport & world projection are still bound right after DrawTheRoom returns.
    if (self->callbacks_.on_draw_world) {
        self->callbacks_.on_draw_world();
    }
}

__declspec(naked) void Gm8Runtime::hook_perform_event_naked() {
    __asm {
        push ebp
        mov  ebp, esp
        push ebx
        push esi
        push edi
        push dword ptr [ebp + 8]   // enumb
        push dword ptr [ebp + 12]  // etype
        push ecx                   // objind
        push edx                   // other
        push eax                   // self
        call Gm8Runtime::hook_perform_event_c
        add  esp, 20
        pop  edi
        pop  esi
        pop  ebx
        pop  ebp
        ret  8
    }
}

namespace {

void call_gm8_perform_event_trampoline(uintptr_t orig, void* self_inst, void* other_inst,
                                       int32_t obj_ind, int32_t ev_type, int32_t ev_num) {
    if (!orig) return;
    __asm {
        push ev_type
        push ev_num
        mov  eax, self_inst
        mov  edx, other_inst
        mov  ecx, obj_ind
        call orig
    }
}

} // namespace

void __cdecl Gm8Runtime::hook_perform_event_c(void* self_inst, void* other_inst,
                                              int32_t obj_ind, int32_t ev_type, int32_t ev_num) {
    Gm8Runtime* rt = s_instance_;
    if (!rt) return;

    const uintptr_t orig = rt->perform_event_hook_.trampoline().address();

    if (!rt->callbacks_.has_event_hook || !rt->callbacks_.has_event_hook(obj_ind, ev_type, ev_num)) {
        call_gm8_perform_event_trampoline(orig, self_inst, other_inst, obj_ind, ev_type, ev_num);
        return;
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
    if (!ctx.cancel) {
        call_gm8_perform_event_trampoline(orig, self_inst, other_inst, obj_ind, ev_type, ev_num);
        if (rt->callbacks_.on_event_post) {
            rt->callbacks_.on_event_post(ctx);
        }
    }
}

int32_t Gm8Runtime::get_instance_id_from_ptr(void* inst) {
    if (!inst || !addrs_.variable_get_value_direct) return -1;
    if (id_var_id_ < 0) {
        id_var_id_ = resolve_var_id("id");
    }
    if (id_var_id_ < 0) return -1;
    Gm8RValue rv{};
    if (!gm8_call_variable_get_value_direct(addrs_.variable_get_value_direct, inst, id_var_id_, 0, &rv)) {
        return -1;
    }
    const int32_t id = (rv.kind == kGm8ValueReal) ? static_cast<int32_t>(rv.val) : -1;
    release_gm8_rvalue(rv);
    return id;
}

Gm8RValue Gm8Runtime::make_owned_gm8_string(const std::string& utf8, Gm8CallArena& arena) {
    if (utf8.empty()) {
        Gm8RValue rv{};
        rv.kind = kGm8ValueString;
        rv.str  = nullptr;
        return rv;
    }
    uintptr_t fn_copy = lookup_builtin("string_copy");
    if (fn_copy) {
        Gm8RValue copy_args[3] = {
            arena.to_rvalue(GMValue::make_string(utf8)),
            arena.to_rvalue(GMValue::make_real(1.0)),
            arena.to_rvalue(GMValue::make_real(static_cast<double>(utf8.size()))),
        };
        Gm8RValue owned{};
        gm8_call_routine(fn_copy, nullptr, nullptr, 3, copy_args, &owned);
        return owned;
    }
    return arena.to_rvalue(GMValue::make_string(utf8));
}

bool Gm8Runtime::install_builtin_hook(std::string_view name, BuiltinHookCallback handler) {
    if (name == "string_copy") {
        log_warn("Gm8Runtime", "Hooking string_copy is disallowed (used internally for string ownership)");
        return false;
    }
    const uintptr_t target = lookup_builtin(name);
    if (!target) {
        log_warn("Gm8Runtime", "Cannot hook unknown GM8 built-in: " + std::string(name));
        return false;
    }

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
            auto h = safetyhook::InlineHook::create(reinterpret_cast<void*>(target), kGm8BuiltinDetours[i]);
            if (!h) {
                log_warn("Gm8Runtime", "Failed to create inline hook for GM8 built-in: " + std::string(name));
                return false;
            }
            slot.used    = true;
            slot.name    = std::string(name);
            slot.handler = std::move(handler);
            slot.hook    = std::move(*h);
            log_info("Gm8Runtime", "Hooked GM8 built-in: " + slot.name);
            return true;
        }
    }

    log_warn("Gm8Runtime", "Maximum GM8 dynamic built-in hook slots (" + std::to_string(kMaxBuiltinHookSlots) + ") reached");
    return false;
}

void Gm8Runtime::remove_builtin_hook(std::string_view name) {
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

void Gm8Runtime::clear_dynamic_hooks() {
    std::lock_guard lock(dynamic_hooks_mutex_);
    for (auto& slot : builtin_hook_slots_) {
        if (slot.used) {
            slot.hook    = {};
            slot.handler = nullptr;
            slot.name.clear();
            slot.used = false;
        }
    }
}

void __cdecl Gm8Runtime::dispatch_builtin_detour(size_t slot_idx, void* inst, void* other,
                                                 int32_t argc, Gm8RValue* out_result,
                                                 int32_t high_idx, Gm8RValue* args_ptr) {
    (void)high_idx;
    Gm8Runtime* rt = s_instance_;
    if (!rt || slot_idx >= kMaxBuiltinHookSlots) return;

    auto& slot = rt->builtin_hook_slots_[slot_idx];
    const uintptr_t orig = slot.hook.trampoline().address();
    if (!orig) return;

    const uint64_t mask = (1ULL << slot_idx);
    if ((t_gm8_builtin_reenter_mask & mask) != 0 || !slot.handler) {
        gm8_call_routine(orig, inst, other, argc, args_ptr, out_result);
        return;
    }

    struct ReenterGuard {
        uint64_t m;
        ReenterGuard(uint64_t bit) : m(bit) { t_gm8_builtin_reenter_mask |= m; }
        ~ReenterGuard() { t_gm8_builtin_reenter_mask &= ~m; }
    } guard(mask);

    BuiltinCallContext ctx;
    ctx.name     = slot.name;
    ctx.self_id  = rt->get_instance_id_from_ptr(inst);
    ctx.other_id = rt->get_instance_id_from_ptr(other);
    if (argc > 0 && args_ptr) {
        ctx.args.reserve(static_cast<size_t>(argc));
        for (int32_t i = 0; i < argc; ++i) {
            ctx.args.push_back(gm8_rvalue_to_gmvalue(args_ptr[i], rt->unicode_strings_));
        }
    }

    ctx.call_original = [&](std::span<const GMValue> call_args) -> GMValue {
        Gm8CallArena arena(rt->unicode_strings_);
        std::vector<Gm8RValue> raw;
        std::vector<size_t> owned_indices;
        raw.reserve(call_args.size());
        for (size_t i = 0; i < call_args.size(); ++i) {
            if (call_args[i].kind == GMValue::Kind::String && !call_args[i].str_val.empty()) {
                raw.push_back(rt->make_owned_gm8_string(call_args[i].str_val, arena));
                owned_indices.push_back(i);
            } else {
                raw.push_back(arena.to_rvalue(call_args[i]));
            }
        }
        Gm8RValue tmp_res{};
        gm8_call_routine(orig, inst, other, static_cast<int32_t>(raw.size()),
                         raw.empty() ? nullptr : raw.data(), &tmp_res);
        for (size_t idx : owned_indices) {
            rt->release_gm8_rvalue(raw[idx]);
        }
        GMValue out = gm8_rvalue_to_gmvalue(tmp_res, rt->unicode_strings_);
        rt->release_gm8_rvalue(tmp_res);
        return out;
    };

    BuiltinHookCallback handler = slot.handler;
    {
        ScopedInstanceContext inst_ctx(inst, other, ctx.self_id, ctx.other_id);
        handler(ctx);
    }

    if (out_result) {
        rt->release_gm8_rvalue(*out_result);
        *out_result = Gm8RValue{};
        if (ctx.result.kind == GMValue::Kind::String) {
            Gm8CallArena arena(rt->unicode_strings_);
            *out_result = rt->make_owned_gm8_string(ctx.result.str_val, arena);
        } else {
            out_result->kind = kGm8ValueReal;
            out_result->val  = ctx.result.as_real(0.0);
        }
    }
}

uintptr_t Gm8Runtime::lookup_builtin(std::string_view name) const {
    std::lock_guard lock(builtins_mutex_);
    auto it = builtins_.find(std::string(name));
    if (it != builtins_.end()) return it->second;
    return 0;
}

bool Gm8Runtime::has_builtin(std::string_view name) const {
    return lookup_builtin(name) != 0;
}

std::vector<std::string> Gm8Runtime::list_builtins() const {
    std::lock_guard lock(builtins_mutex_);
    std::vector<std::string> out;
    out.reserve(builtins_.size());
    for (const auto& [k, _] : builtins_) out.push_back(k);
    std::sort(out.begin(), out.end());
    return out;
}

void Gm8Runtime::release_gm8_rvalue(Gm8RValue& rv) {
    if (rv.kind == kGm8ValueString && rv.str && addrs_.delphi_str_clr) {
        // Delphi 2010 AnsiString and UnicodeString share the exact same 12-byte header layout
        // (refCount at -8, elemSize at -10), so @UStrClr / @LStrClr safely decrements & frees refCount > 0.
        const auto* ref_ptr = reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(rv.str) - 8);
        if (*ref_ptr > 0) {
            gm8_call_str_clr(addrs_.delphi_str_clr, &rv.str);
        }
    }
    rv.str = nullptr;
}

std::optional<GMValue> Gm8Runtime::call_builtin(std::string_view name, std::span<const GMValue> args) {
    uintptr_t fn = lookup_builtin(name);
    if (!fn) {
        return std::nullopt;
    }

    if (name == "instance_destroy" && !current_self_ptr()) {
        log_warn("Gm8Runtime", "instance_destroy() requires an active self instance (wrap with gm.with(id, () => gml.instance_destroy()))");
        return GMValue::make_real(0.0);
    }

    // Allocate Delphi heap-owned refcounted copies for non-empty string arguments via string_copy
    // so both read-only builtins (draw_text) and retaining builtins (ds_list_add, ds_map_add) are
    // 100% safe without dangling pointers or leaks.
    const uintptr_t fn_copy = (name != "string_copy" && addrs_.delphi_str_clr != 0)
                                  ? lookup_builtin("string_copy")
                                  : 0;

    Gm8CallArena arena(unicode_strings_);
    std::vector<Gm8RValue> raw_args;
    std::vector<size_t> owned_arg_indices;
    raw_args.reserve(args.size());

    for (size_t i = 0; i < args.size(); ++i) {
        const auto& a = args[i];
        if (fn_copy && a.kind == GMValue::Kind::String && !a.str_val.empty()) {
            Gm8RValue copy_args[3] = {
                arena.to_rvalue(a),
                arena.to_rvalue(GMValue::make_real(1.0)),
                arena.to_rvalue(GMValue::make_real(static_cast<double>(a.str_val.size()))),
            };
            Gm8RValue owned_str{};
            gm8_call_routine(fn_copy, nullptr, nullptr, 3, copy_args, &owned_str);
            raw_args.push_back(owned_str);
            owned_arg_indices.push_back(i);
        } else {
            raw_args.push_back(arena.to_rvalue(a));
        }
    }

    Gm8RValue res{};
    gm8_call_routine(fn, current_self_ptr(), current_other_ptr(), static_cast<int32_t>(raw_args.size()),
                     raw_args.empty() ? nullptr : raw_args.data(), &res);

    for (size_t idx : owned_arg_indices) {
        release_gm8_rvalue(raw_args[idx]);
    }

    GMValue out = gm8_rvalue_to_gmvalue(res, unicode_strings_);
    release_gm8_rvalue(res);
    return out;
}

int32_t Gm8Runtime::resolve_var_id(std::string_view name) {
    if (!addrs_.code_variable_find) return -1;
    Gm8CallArena arena(unicode_strings_);
    void* dstr = arena.make_delphi_string(name);
    return gm8_call_code_variable_find(addrs_.code_variable_find, dstr);
}

int32_t Gm8Runtime::first_global_builtin_id() {
    if (first_global_builtin_id_ < 0) {
        // In GM8 Variable_BuiltIn_Init, all instance built-ins (x, y, ...) precede `argument_relative..argument_count`
        // and `room` is the first global built-in variable safe to invoke with inst == nullptr.
        first_global_builtin_id_ = resolve_var_id("room");
    }
    return first_global_builtin_id_;
}

std::optional<GMValue> Gm8Runtime::get_global_var(std::string_view name, std::span<const int32_t> indices) {
    // Strictly query user `global.<name>` via GM8's Variable_Global table so names colliding with
    // built-ins (e.g. `global.room`, `global.x`, `global.room_caption`) are never shadowed.
    GMValue name_val = GMValue::make_string(std::string(name));
    auto exists_v = call_builtin("variable_global_exists", std::span(&name_val, 1));
    if (!exists_v || !exists_v->as_bool()) {
        return std::nullopt;
    }

    if (indices.empty()) {
        return call_builtin("variable_global_get", std::span(&name_val, 1));
    }
    if (indices.size() == 1) {
        if (indices[0] < 0) return std::nullopt;
        GMValue args[2] = {name_val, GMValue::make_real(static_cast<double>(indices[0]))};
        return call_builtin("variable_global_array_get", std::span(args, 2));
    }
    if (indices.size() == 2) {
        if (indices[0] < 0 || indices[0] >= 32000 || indices[1] < 0 || indices[1] >= 32000) {
            return std::nullopt;
        }
        GMValue args[3] = {
            name_val,
            GMValue::make_real(static_cast<double>(indices[0])),
            GMValue::make_real(static_cast<double>(indices[1])),
        };
        return call_builtin("variable_global_array2_get", std::span(args, 3));
    }
    log_warn("Gm8Runtime", "GM8 arrays support at most 2 dimensions (got " + std::to_string(indices.size()) + ")");
    return std::nullopt;
}

bool Gm8Runtime::set_global_var(std::string_view name, const GMValue& value, std::span<const int32_t> indices) {
    // Strictly assign user `global.<name>`; call_builtin handles Delphi heap-owned string handoff.
    GMValue name_val = GMValue::make_string(std::string(name));

    if (value.kind == GMValue::Kind::Array) {
        if (indices.empty()) {
            bool is_2d = false;
            for (const auto& elem : value.arr_val) {
                if (elem.kind == GMValue::Kind::Array) {
                    is_2d = true;
                    break;
                }
            }
            if (is_2d) {
                for (size_t r = 0; r < value.arr_val.size() && r < 32000; ++r) {
                    const auto& row = value.arr_val[r];
                    if (row.kind == GMValue::Kind::Array) {
                        for (size_t c = 0; c < row.arr_val.size() && c < 32000; ++c) {
                            int32_t ij[2] = {static_cast<int32_t>(r), static_cast<int32_t>(c)};
                            if (!set_global_var(name, row.arr_val[c], std::span<const int32_t>(ij, 2))) return false;
                        }
                    } else {
                        int32_t ij[2] = {static_cast<int32_t>(r), 0};
                        if (!set_global_var(name, row, std::span<const int32_t>(ij, 2))) return false;
                    }
                }
                return true;
            }
            for (size_t i = 0; i < value.arr_val.size() && i < 32000; ++i) {
                int32_t idx = static_cast<int32_t>(i);
                if (!set_global_var(name, value.arr_val[i], std::span<const int32_t>(&idx, 1))) return false;
            }
            return true;
        }
        if (indices.size() == 1 && indices[0] >= 0 && indices[0] < 32000) {
            for (size_t c = 0; c < value.arr_val.size() && c < 32000; ++c) {
                int32_t ij[2] = {indices[0], static_cast<int32_t>(c)};
                if (!set_global_var(name, value.arr_val[c], std::span<const int32_t>(ij, 2))) return false;
            }
            return true;
        }
        log_warn("Gm8Runtime", "GM8 arrays support at most 2 dimensions");
        return false;
    }

    if (indices.empty()) {
        GMValue args[2] = {name_val, value};
        return call_builtin("variable_global_set", std::span(args, 2)).has_value();
    }
    if (indices.size() == 1) {
        if (indices[0] < 0) return false;
        GMValue args[3] = {name_val, GMValue::make_real(static_cast<double>(indices[0])), value};
        return call_builtin("variable_global_array_set", std::span(args, 3)).has_value();
    }
    if (indices.size() == 2) {
        if (indices[0] < 0 || indices[0] >= 32000 || indices[1] < 0 || indices[1] >= 32000) {
            return false;
        }
        GMValue args[4] = {
            name_val,
            GMValue::make_real(static_cast<double>(indices[0])),
            GMValue::make_real(static_cast<double>(indices[1])),
            value,
        };
        return call_builtin("variable_global_array2_set", std::span(args, 4)).has_value();
    }
    log_warn("Gm8Runtime", "GM8 arrays support at most 2 dimensions (got " + std::to_string(indices.size()) + ")");
    return false;
}

std::optional<GMValue> Gm8Runtime::get_builtin_var(std::string_view name, int32_t array_index) {
    if (!addrs_.variable_get_value_direct) return std::nullopt;
    const int32_t first_global = first_global_builtin_id();
    const int32_t var_ind = resolve_var_id(name);
    if (first_global < 0 || var_ind < first_global || var_ind >= 10000) {
        return std::nullopt;
    }

    Gm8RValue res{};
    const int32_t arr = (array_index >= 0) ? array_index : 0;
    if (!gm8_call_variable_get_value_direct(addrs_.variable_get_value_direct, nullptr, var_ind, arr, &res)) {
        return std::nullopt;
    }
    GMValue out = gm8_rvalue_to_gmvalue(res, unicode_strings_);
    release_gm8_rvalue(res);
    return out;
}

bool Gm8Runtime::set_builtin_var(std::string_view name, const GMValue& value, int32_t array_index) {
    if (!addrs_.variable_set_value_direct) return false;
    const int32_t first_global = first_global_builtin_id();
    const int32_t var_ind = resolve_var_id(name);
    if (first_global < 0 || var_ind < first_global || var_ind >= 10000) {
        return false;
    }

    Gm8CallArena arena(unicode_strings_);
    const int32_t arr = (array_index >= 0) ? array_index : 0;

    if (value.kind == GMValue::Kind::String && !value.str_val.empty()) {
        uintptr_t fn_copy = lookup_builtin("string_copy");
        if (fn_copy) {
            Gm8RValue copy_args[3] = {
                arena.to_rvalue(value),
                arena.to_rvalue(GMValue::make_real(1.0)),
                arena.to_rvalue(GMValue::make_real(static_cast<double>(value.str_val.size()))),
            };
            Gm8RValue owned_str{};
            gm8_call_routine(fn_copy, nullptr, nullptr, 3, copy_args, &owned_str);
            bool ok = gm8_call_variable_set_value_direct(addrs_.variable_set_value_direct, nullptr, var_ind, arr, &owned_str);
            release_gm8_rvalue(owned_str);
            return ok;
        }
    }

    Gm8RValue rv = arena.to_rvalue(value);
    return gm8_call_variable_set_value_direct(addrs_.variable_set_value_direct, nullptr, var_ind, arr, &rv);
}

std::optional<GMValue> Gm8Runtime::get_instance_var(int32_t inst_id, std::string_view name,
                                                    std::span<const int32_t> indices) {
    if (!addrs_.variable_get_value || !addrs_.code_variable_find) {
        return std::nullopt;
    }
    int32_t flat_idx = 0;
    if (indices.size() == 1) {
        if (indices[0] < 0) return std::nullopt;
        flat_idx = indices[0];
    } else if (indices.size() == 2) {
        if (indices[0] < 0 || indices[0] >= 32000 || indices[1] < 0 || indices[1] >= 32000) {
            return std::nullopt;
        }
        flat_idx = indices[0] * 32000 + indices[1];
    } else if (indices.size() > 2) {
        log_warn("Gm8Runtime", "GM8 arrays support at most 2 dimensions (got " + std::to_string(indices.size()) + ")");
        return std::nullopt;
    }

    const int32_t var_ind = resolve_var_id(name);
    if (var_ind < 0) return std::nullopt;

    Gm8RValue res{};
    if (!gm8_call_variable_get_value(addrs_.variable_get_value, inst_id, var_ind, flat_idx, &res)) {
        return std::nullopt;
    }
    GMValue out = gm8_rvalue_to_gmvalue(res, unicode_strings_);
    release_gm8_rvalue(res);
    return out;
}

bool Gm8Runtime::set_instance_var_flat(int32_t inst_id, int32_t var_ind, int32_t flat_idx, const GMValue& value) {
    Gm8CallArena arena(unicode_strings_);

    if (value.kind == GMValue::Kind::String) {
        uintptr_t fn_copy = lookup_builtin("string_copy");
        if (fn_copy) {
            Gm8RValue copy_args[3] = {
                arena.to_rvalue(value),
                arena.to_rvalue(GMValue::make_real(1.0)),
                arena.to_rvalue(GMValue::make_real(static_cast<double>(value.str_val.size()))),
            };
            Gm8RValue owned_str{};
            gm8_call_routine(fn_copy, nullptr, nullptr, 3, copy_args, &owned_str);
            bool ok = gm8_call_variable_set_value(addrs_.variable_set_value, inst_id, var_ind, flat_idx, &owned_str);
            release_gm8_rvalue(owned_str);
            return ok;
        }
    }

    Gm8RValue rv = arena.to_rvalue(value);
    return gm8_call_variable_set_value(addrs_.variable_set_value, inst_id, var_ind, flat_idx, &rv);
}

bool Gm8Runtime::set_instance_var(int32_t inst_id, std::string_view name, const GMValue& value,
                                  std::span<const int32_t> indices) {
    if (!addrs_.variable_set_value || !addrs_.code_variable_find) {
        return false;
    }
    const int32_t var_ind = resolve_var_id(name);
    if (var_ind < 0) return false;

    if (value.kind == GMValue::Kind::Array) {
        if (indices.empty()) {
            bool is_2d = false;
            for (const auto& elem : value.arr_val) {
                if (elem.kind == GMValue::Kind::Array) {
                    is_2d = true;
                    break;
                }
            }
            if (is_2d) {
                for (size_t r = 0; r < value.arr_val.size() && r < 32000; ++r) {
                    const auto& row = value.arr_val[r];
                    if (row.kind == GMValue::Kind::Array) {
                        for (size_t c = 0; c < row.arr_val.size() && c < 32000; ++c) {
                            const int32_t flat = static_cast<int32_t>(r) * 32000 + static_cast<int32_t>(c);
                            if (!set_instance_var_flat(inst_id, var_ind, flat, row.arr_val[c])) return false;
                        }
                    } else {
                        const int32_t flat = static_cast<int32_t>(r) * 32000;
                        if (!set_instance_var_flat(inst_id, var_ind, flat, row)) return false;
                    }
                }
                return true;
            }
            for (size_t i = 0; i < value.arr_val.size() && i < 32000; ++i) {
                if (!set_instance_var_flat(inst_id, var_ind, static_cast<int32_t>(i), value.arr_val[i])) return false;
            }
            return true;
        }
        if (indices.size() == 1 && indices[0] >= 0 && indices[0] < 32000) {
            for (size_t c = 0; c < value.arr_val.size() && c < 32000; ++c) {
                const int32_t flat = indices[0] * 32000 + static_cast<int32_t>(c);
                if (!set_instance_var_flat(inst_id, var_ind, flat, value.arr_val[c])) return false;
            }
            return true;
        }
        log_warn("Gm8Runtime", "GM8 arrays support at most 2 dimensions");
        return false;
    }

    int32_t flat_idx = 0;
    if (indices.size() == 1) {
        if (indices[0] < 0) return false;
        flat_idx = indices[0];
    } else if (indices.size() == 2) {
        if (indices[0] < 0 || indices[0] >= 32000 || indices[1] < 0 || indices[1] >= 32000) {
            return false;
        }
        flat_idx = indices[0] * 32000 + indices[1];
    } else if (indices.size() > 2) {
        log_warn("Gm8Runtime", "GM8 arrays support at most 2 dimensions (got " + std::to_string(indices.size()) + ")");
        return false;
    }

    return set_instance_var_flat(inst_id, var_ind, flat_idx, value);
}

void* Gm8Runtime::find_instance_ptr(int32_t inst_id) {
    if (inst_id < 100000 || !addrs_.run_room_ptr_ptr || !addrs_.room_get_instance) {
        return nullptr;
    }

    void* const* room_slot = *reinterpret_cast<void* const* const*>(addrs_.run_room_ptr_ptr);
    if (!room_slot || !*room_slot) return nullptr;
    void* room = *room_slot;

    const int32_t inst_count = *reinterpret_cast<const int32_t*>(static_cast<const uint8_t*>(room) + 0x68);
    if (inst_count <= 0 || inst_count > 100000) return nullptr;

    for (int32_t i = 0; i < inst_count; ++i) {
        void* inst = gm8_call_room_get_instance(addrs_.room_get_instance, room, i);
        if (!inst) continue;
        if (*(static_cast<const uint8_t*>(inst) + 0x108) != 0) continue; // i_marked
        if (get_instance_id_from_ptr(inst) == inst_id) {
            return inst;
        }
    }
    return nullptr;
}

void Gm8Runtime::destroy_instance(int32_t target, bool execute_event) {
    if (target == -4) return; // noone
    const uintptr_t fn = lookup_builtin("instance_destroy");
    if (!fn && execute_event) return;

    void* const prev_self  = current_self_ptr();
    void* const prev_other = current_other_ptr();

    auto destroy_ptr = [&](void* ptr) {
        if (!ptr) return;
        if (execute_event) {
            Gm8RValue res{};
            gm8_call_routine(fn, ptr, prev_self, 0, nullptr, &res);
            release_gm8_rvalue(res);
        } else {
            // GM8 Command_Destroy performs Destroy event then sets CInstance::i_marked (+0x108) = 1.
            *(static_cast<uint8_t*>(ptr) + 0x108) = 1;
        }
    };

    if (target == -1) { // self
        if (!prev_self) {
            log_warn("Gm8Runtime", "gm.instance_destroy() called without an active self instance");
            return;
        }
        destroy_ptr(prev_self);
    } else if (target == -2) { // other
        if (!prev_other) {
            log_warn("Gm8Runtime", "gm.instance_destroy(other) called without an active other instance");
            return;
        }
        destroy_ptr(prev_other);
    } else if (target >= 100000) {
        destroy_ptr(find_instance_ptr(target));
    } else if (target == -3 || target >= 0) {
        auto ids = list_instance_ids(target);
        for (int32_t id : ids) {
            destroy_ptr(find_instance_ptr(id));
        }
    }
}

std::vector<std::string> Gm8Runtime::get_instance_var_names(int32_t inst_id) {
    std::vector<std::string> names;
    if (!addrs_.code_variable_find_name) {
        return names;
    }

    void* target_inst = find_instance_ptr(inst_id);
    if (!target_inst) return names;

    // CInstance::i_vars (+0x104) -> CVariableList { vtable@+0, RVariable* vars@+4, int32 numb@+8 }
    // Each RVariable is 40 bytes with `int32 ind` at offset +0.
    const auto* ivars = *reinterpret_cast<const uint8_t* const*>(
        static_cast<const uint8_t*>(target_inst) + 0x104);
    if (!ivars) return names;

    const auto* vars_base = *reinterpret_cast<const uint8_t* const*>(ivars + 0x04);
    const int32_t var_numb = *reinterpret_cast<const int32_t*>(ivars + 0x08);
    if (!vars_base || var_numb <= 0 || var_numb > 10000) return names;

    names.reserve(static_cast<size_t>(var_numb));
    for (int32_t i = 0; i < var_numb; ++i) {
        const int32_t var_ind = *reinterpret_cast<const int32_t*>(vars_base + static_cast<size_t>(i) * 40);
        void* dstr = nullptr;
        gm8_call_code_variable_find_name(addrs_.code_variable_find_name, var_ind, &dstr);
        if (dstr) {
            std::string vn = gm8_read_delphi_string(dstr, unicode_strings_);
            gm8_call_str_clr(addrs_.delphi_str_clr, &dstr);
            if (!vn.empty()) {
                names.push_back(std::move(vn));
            }
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

void Gm8Runtime::ensure_asset_cache() {
    if (asset_cache_built_) return;
    asset_cache_built_ = true;

    // Scan all 9 GM8 named resource tables once in GM8 Code_Constant_Find priority order for O(1) lookups.
    // Note: Large fangames (e.g. Kamilia 3) can have 500+ deleted-slot gaps at the start of tables,
    // so use a generous empty-streak window (4096) and walk `room_first` -> `room_next` for rooms.
    struct ResourceTable {
        const char* exists_fn;
        const char* name_fn;
    };
    static constexpr ResourceTable kTables[] = {
        {"object_exists",     "object_get_name"},
        {"sprite_exists",     "sprite_get_name"},
        {"sound_exists",      "sound_get_name"},
        {"background_exists", "background_get_name"},
        {"path_exists",       "path_get_name"},
        {"font_exists",       "font_get_name"},
        {"timeline_exists",   "timeline_get_name"},
        {"script_exists",     "script_get_name"},
    };

    for (const auto& tbl : kTables) {
        if (!lookup_builtin(tbl.exists_fn) || !lookup_builtin(tbl.name_fn)) continue;
        int32_t empty_streak = 0;
        for (int32_t idx = 0; idx < 32768 && empty_streak < 4096; ++idx) {
            GMValue arg = GMValue::make_real(static_cast<double>(idx));
            auto ex = call_builtin(tbl.exists_fn, std::span(&arg, 1));
            if (ex && ex->as_bool()) {
                empty_streak = 0;
                auto nm = call_builtin(tbl.name_fn, std::span(&arg, 1));
                if (nm && nm->is_string() && !nm->str_val.empty()) {
                    asset_cache_.emplace(nm->str_val, idx);
                }
            } else {
                ++empty_streak;
            }
        }
    }

    // Walk rooms via `room_first` -> `room_next` so arbitrary deleted-room gaps are never missed.
    if (lookup_builtin("room_get_name") && lookup_builtin("room_next")) {
        auto cur_v = get_builtin_var("room_first");
        int32_t cur = cur_v ? static_cast<int32_t>(cur_v->as_real(-1.0)) : -1;
        for (int32_t guard = 0; cur >= 0 && guard < 32768; ++guard) {
            GMValue arg = GMValue::make_real(static_cast<double>(cur));
            auto nm = call_builtin("room_get_name", std::span(&arg, 1));
            if (nm && nm->is_string() && !nm->str_val.empty()) {
                asset_cache_.emplace(nm->str_val, cur);
            }
            auto nxt = call_builtin("room_next", std::span(&arg, 1));
            const int32_t next_id = nxt ? static_cast<int32_t>(nxt->as_real(-1.0)) : -1;
            if (next_id < 0 || next_id == cur) break;
            cur = next_id;
        }
    } else if (lookup_builtin("room_exists") && lookup_builtin("room_get_name")) {
        int32_t empty_streak = 0;
        for (int32_t idx = 0; idx < 32768 && empty_streak < 4096; ++idx) {
            GMValue arg = GMValue::make_real(static_cast<double>(idx));
            auto ex = call_builtin("room_exists", std::span(&arg, 1));
            if (ex && ex->as_bool()) {
                empty_streak = 0;
                auto nm = call_builtin("room_get_name", std::span(&arg, 1));
                if (nm && nm->is_string() && !nm->str_val.empty()) {
                    asset_cache_.emplace(nm->str_val, idx);
                }
            } else {
                ++empty_streak;
            }
        }
    }

    log_info("Gm8Runtime", "Indexed " + std::to_string(asset_cache_.size()) +
                           " assets across all 9 GM8 resource tables");
}

int32_t Gm8Runtime::find_asset_index(std::string_view name) {
    ensure_asset_cache();
    if (auto it = asset_cache_.find(std::string(name)); it != asset_cache_.end()) {
        return it->second;
    }
    return -1;
}

std::optional<double> Gm8Runtime::get_draw_font() {
    if (addrs_.draw_font_addr) {
        return static_cast<double>(*reinterpret_cast<const int32_t*>(addrs_.draw_font_addr));
    }
    return std::nullopt;
}

std::optional<double> Gm8Runtime::get_draw_halign() {
    if (addrs_.draw_halign_addr) {
        return static_cast<double>(*reinterpret_cast<const int32_t*>(addrs_.draw_halign_addr));
    }
    return std::nullopt;
}

std::optional<double> Gm8Runtime::get_draw_valign() {
    if (addrs_.draw_valign_addr) {
        return static_cast<double>(*reinterpret_cast<const int32_t*>(addrs_.draw_valign_addr));
    }
    return std::nullopt;
}

} // namespace gmml
