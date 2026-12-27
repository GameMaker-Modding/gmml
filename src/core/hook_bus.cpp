#include "core/hook_bus.h"

#include "common/log.h"
#include "core/runtime.h"

#include <algorithm>
#include <unordered_set>

namespace gmml {

void HookBus::set_runtime(IGMRuntime* runtime) {
    std::lock_guard lock(mutex_);
    runtime_ = runtime;
}

uint64_t HookBus::add_void_hook(HookPhase phase, std::string owner, VoidHookCallback cb) {
    std::lock_guard lock(mutex_);
    const uint64_t id = next_id_++;
    void_entries_.push_back(VoidEntry{id, phase, std::move(owner), std::move(cb)});
    return id;
}

uint64_t HookBus::add_room_hook(HookPhase phase, std::string owner, RoomHookCallback cb) {
    std::lock_guard lock(mutex_);
    const uint64_t id = next_id_++;
    room_entries_.push_back(RoomEntry{id, phase, std::move(owner), std::move(cb)});
    return id;
}

uint64_t HookBus::add_event_hook(bool is_post, int32_t object_index, int32_t event_type, int32_t event_number,
                                 std::string owner, EventHookCallback cb) {
    std::lock_guard lock(mutex_);
    const uint64_t id = next_id_++;
    event_entries_.push_back(EventEntry{id, is_post, object_index, event_type, event_number, std::move(owner), std::move(cb)});
    event_hook_count_.store(static_cast<uint32_t>(event_entries_.size()), std::memory_order_relaxed);
    return id;
}

uint64_t HookBus::add_builtin_hook(std::string name, std::string owner, BuiltinHookCallback cb) {
    IGMRuntime* rt = nullptr;
    bool need_install = false;
    uint64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        rt = runtime_;
        need_install = std::none_of(builtin_entries_.begin(), builtin_entries_.end(),
                                    [&](const NamedCallEntry& e) { return e.name == name; });
        if (need_install && !rt) {
            return 0;
        }
        id = next_id_++;
        builtin_entries_.push_back(NamedCallEntry{id, name, std::move(owner), std::move(cb)});
    }

    if (need_install) {
        bool ok = rt->install_builtin_hook(name, [this](BuiltinCallContext& ctx) { dispatch_builtin(ctx); });
        if (!ok) {
            std::lock_guard lock(mutex_);
            std::erase_if(builtin_entries_, [id](const NamedCallEntry& e) { return e.id == id; });
            return 0;
        }
    }
    return id;
}

uint64_t HookBus::add_yyc_hook(std::string name, std::string owner, BuiltinHookCallback cb) {
    IGMRuntime* rt = nullptr;
    bool need_install = false;
    uint64_t id = 0;
    {
        std::lock_guard lock(mutex_);
        rt = runtime_;
        need_install = std::none_of(yyc_entries_.begin(), yyc_entries_.end(),
                                    [&](const NamedCallEntry& e) { return e.name == name; });
        if (need_install && !rt) {
            return 0;
        }
        id = next_id_++;
        yyc_entries_.push_back(NamedCallEntry{id, name, std::move(owner), std::move(cb)});
    }

    if (need_install) {
        bool ok = rt->install_yyc_hook(name, [this](BuiltinCallContext& ctx) { dispatch_yyc(ctx); });
        if (!ok) {
            std::lock_guard lock(mutex_);
            std::erase_if(yyc_entries_, [id](const NamedCallEntry& e) { return e.id == id; });
            return 0;
        }
    }
    return id;
}

void HookBus::remove_by_id(uint64_t id) {
    IGMRuntime* rt = nullptr;
    std::vector<std::string> unhook_builtins;
    std::vector<std::string> unhook_yyc;
    {
        std::lock_guard lock(mutex_);
        rt = runtime_;
        std::erase_if(void_entries_, [id](const VoidEntry& e) { return e.id == id; });
        std::erase_if(room_entries_, [id](const RoomEntry& e) { return e.id == id; });
        std::erase_if(event_entries_, [id](const EventEntry& e) { return e.id == id; });
        event_hook_count_.store(static_cast<uint32_t>(event_entries_.size()), std::memory_order_relaxed);

        std::string removed_builtin;
        for (const auto& e : builtin_entries_) {
            if (e.id == id) { removed_builtin = e.name; break; }
        }
        if (!removed_builtin.empty()) {
            std::erase_if(builtin_entries_, [id](const NamedCallEntry& e) { return e.id == id; });
            bool still_used = std::any_of(builtin_entries_.begin(), builtin_entries_.end(),
                                          [&](const NamedCallEntry& e) { return e.name == removed_builtin; });
            if (!still_used) unhook_builtins.push_back(std::move(removed_builtin));
        }

        std::string removed_yyc;
        for (const auto& e : yyc_entries_) {
            if (e.id == id) { removed_yyc = e.name; break; }
        }
        if (!removed_yyc.empty()) {
            std::erase_if(yyc_entries_, [id](const NamedCallEntry& e) { return e.id == id; });
            bool still_used = std::any_of(yyc_entries_.begin(), yyc_entries_.end(),
                                          [&](const NamedCallEntry& e) { return e.name == removed_yyc; });
            if (!still_used) unhook_yyc.push_back(std::move(removed_yyc));
        }
    }

    if (rt) {
        for (const auto& n : unhook_builtins) rt->remove_builtin_hook(n);
        for (const auto& n : unhook_yyc)      rt->remove_yyc_hook(n);
    }
}

void HookBus::remove_by_owner(const std::string& owner) {
    IGMRuntime* rt = nullptr;
    std::vector<std::string> unhook_builtins;
    std::vector<std::string> unhook_yyc;
    {
        std::lock_guard lock(mutex_);
        rt = runtime_;
        std::erase_if(void_entries_, [&](const VoidEntry& e) { return e.owner == owner; });
        std::erase_if(room_entries_, [&](const RoomEntry& e) { return e.owner == owner; });
        std::erase_if(event_entries_, [&](const EventEntry& e) { return e.owner == owner; });
        event_hook_count_.store(static_cast<uint32_t>(event_entries_.size()), std::memory_order_relaxed);

        std::unordered_set<std::string> touched_b;
        for (const auto& e : builtin_entries_) {
            if (e.owner == owner) touched_b.insert(e.name);
        }
        std::erase_if(builtin_entries_, [&](const NamedCallEntry& e) { return e.owner == owner; });
        for (const auto& n : touched_b) {
            bool still_used = std::any_of(builtin_entries_.begin(), builtin_entries_.end(),
                                          [&](const NamedCallEntry& e) { return e.name == n; });
            if (!still_used) unhook_builtins.push_back(n);
        }

        std::unordered_set<std::string> touched_y;
        for (const auto& e : yyc_entries_) {
            if (e.owner == owner) touched_y.insert(e.name);
        }
        std::erase_if(yyc_entries_, [&](const NamedCallEntry& e) { return e.owner == owner; });
        for (const auto& n : touched_y) {
            bool still_used = std::any_of(yyc_entries_.begin(), yyc_entries_.end(),
                                          [&](const NamedCallEntry& e) { return e.name == n; });
            if (!still_used) unhook_yyc.push_back(n);
        }
    }

    if (rt) {
        for (const auto& n : unhook_builtins) rt->remove_builtin_hook(n);
        for (const auto& n : unhook_yyc)      rt->remove_yyc_hook(n);
    }
}

void HookBus::clear() {
    IGMRuntime* rt = nullptr;
    {
        std::lock_guard lock(mutex_);
        rt = runtime_;
        void_entries_.clear();
        room_entries_.clear();
        event_entries_.clear();
        builtin_entries_.clear();
        yyc_entries_.clear();
        event_hook_count_.store(0, std::memory_order_relaxed);
    }
    if (rt) {
        rt->clear_dynamic_hooks();
    }
}

void HookBus::dispatch_void(HookPhase phase) {
    std::vector<VoidHookCallback> snapshot;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : void_entries_) {
            if (e.phase == phase) {
                snapshot.push_back(e.cb);
            }
        }
    }
    for (const auto& cb : snapshot) {
        try {
            cb();
        } catch (const std::exception& ex) {
            log_error("HookBus", std::string("Exception in hook callback: ") + ex.what());
        } catch (...) {
            log_error("HookBus", "Unknown exception in hook callback");
        }
    }
}

void HookBus::dispatch_room(HookPhase phase, const RoomHookContext& ctx) {
    std::vector<RoomHookCallback> snapshot;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : room_entries_) {
            if (e.phase == phase) {
                snapshot.push_back(e.cb);
            }
        }
    }
    for (const auto& cb : snapshot) {
        try {
            cb(ctx);
        } catch (const std::exception& ex) {
            log_error("HookBus", std::string("Exception in room hook callback: ") + ex.what());
        } catch (...) {
            log_error("HookBus", "Unknown exception in room hook callback");
        }
    }
}

bool HookBus::event_entry_matches(const EventEntry& e, int32_t obj_idx, int32_t ev_type, int32_t ev_num) {
    if (e.object_index != -3 && e.object_index != obj_idx) return false;
    if (e.event_type >= 0 && e.event_type != ev_type) return false;
    if (e.event_number >= 0 && e.event_number != ev_num) return false;
    return true;
}

bool HookBus::matches_event(int32_t object_index, int32_t event_type, int32_t event_number) const {
    if (!has_event_hooks()) return false;
    std::lock_guard lock(mutex_);
    for (const auto& e : event_entries_) {
        if (event_entry_matches(e, object_index, event_type, event_number)) {
            return true;
        }
    }
    return false;
}

void HookBus::dispatch_event(bool is_post, EventHookContext& ctx) {
    if (!has_event_hooks()) return;
    std::vector<EventHookCallback> snapshot;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : event_entries_) {
            if (e.is_post == is_post && event_entry_matches(e, ctx.object_index, ctx.event_type, ctx.event_number)) {
                snapshot.push_back(e.cb);
            }
        }
    }
    for (const auto& cb : snapshot) {
        try {
            cb(ctx);
        } catch (const std::exception& ex) {
            log_error("HookBus", std::string("Exception in event hook callback: ") + ex.what());
        } catch (...) {
            log_error("HookBus", "Unknown exception in event hook callback");
        }
    }
}

void HookBus::dispatch_call_chain(const std::vector<BuiltinHookCallback>& chain, BuiltinCallContext& ctx) {
    if (chain.empty()) {
        if (ctx.call_original) {
            ctx.result = ctx.call_original(ctx.args);
            ctx.called_original = true;
        }
        return;
    }

    // Wrap chain[0] -> chain[1] -> ... -> engine original so nested mods compose cleanly.
    const auto base_orig = ctx.call_original;
    std::function<GMValue(size_t, std::span<const GMValue>)> invoke_level;
    invoke_level = [&](size_t idx, std::span<const GMValue> cur_args) -> GMValue {
        if (idx >= chain.size()) {
            ctx.called_original = true;
            return base_orig ? base_orig(cur_args) : GMValue::make_undefined();
        }

        BuiltinCallContext sub;
        sub.name     = ctx.name;
        sub.self_id  = ctx.self_id;
        sub.other_id = ctx.other_id;
        sub.args.assign(cur_args.begin(), cur_args.end());
        sub.call_original = [&](std::span<const GMValue> next_args) -> GMValue {
            sub.called_original = true;
            return invoke_level(idx + 1, next_args);
        };

        try {
            chain[idx](sub);
        } catch (const std::exception& ex) {
            log_error("HookBus", std::string("Exception in call hook (") + ctx.name + "): " + ex.what());
        } catch (...) {
            log_error("HookBus", "Unknown exception in call hook (" + ctx.name + ")");
        }

        if (sub.called_original) {
            ctx.called_original = true;
            return sub.result;
        }
        if (sub.cancel) {
            ctx.cancel = true;
            return sub.result;
        }
        return invoke_level(idx + 1, sub.args);
    };

    ctx.result = invoke_level(0, ctx.args);
}

void HookBus::dispatch_builtin(BuiltinCallContext& ctx) {
    std::vector<BuiltinHookCallback> snapshot;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : builtin_entries_) {
            if (e.name == ctx.name) {
                snapshot.push_back(e.cb);
            }
        }
    }
    dispatch_call_chain(snapshot, ctx);
}

void HookBus::dispatch_yyc(BuiltinCallContext& ctx) {
    std::vector<BuiltinHookCallback> snapshot;
    {
        std::lock_guard lock(mutex_);
        for (const auto& e : yyc_entries_) {
            if (e.name == ctx.name) {
                snapshot.push_back(e.cb);
            }
        }
    }
    dispatch_call_chain(snapshot, ctx);
}

} // namespace gmml
