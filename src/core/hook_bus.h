#pragma once

#include "common/gm_value.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace gmml {

class IGMRuntime;

enum class HookPhase : uint8_t {
    StepPre = 0,
    StepPost,
    DrawWorld,
    DrawGui,
    RoomStart,
    RoomEnd,
};

struct RoomHookContext {
    int32_t     room_id = -1;
    std::string room_name;
};

struct EventHookContext {
    int32_t self_id = -1;
    int32_t other_id = -1;
    int32_t object_index = -1;
    int32_t event_type = -1;
    int32_t event_number = -1;
    bool    cancel = false;
};

struct BuiltinCallContext {
    std::string          name;
    int32_t              self_id = -1;
    int32_t              other_id = -1;
    std::vector<GMValue> args;
    GMValue              result;
    bool                 cancel = false;
    bool                 called_original = false;
    std::function<GMValue(std::span<const GMValue>)> call_original;
};

using VoidHookCallback    = std::function<void()>;
using RoomHookCallback    = std::function<void(const RoomHookContext&)>;
using EventHookCallback   = std::function<void(EventHookContext&)>;
using BuiltinHookCallback = std::function<void(BuiltinCallContext&)>;

class HookBus {
public:
    void set_runtime(IGMRuntime* runtime);

    uint64_t add_void_hook(HookPhase phase, std::string owner, VoidHookCallback cb);
    uint64_t add_room_hook(HookPhase phase, std::string owner, RoomHookCallback cb);
    uint64_t add_event_hook(bool is_post, int32_t object_index, int32_t event_type, int32_t event_number,
                            std::string owner, EventHookCallback cb);
    uint64_t add_builtin_hook(std::string name, std::string owner, BuiltinHookCallback cb);
    uint64_t add_yyc_hook(std::string name, std::string owner, BuiltinHookCallback cb);

    void remove_by_id(uint64_t id);
    void remove_by_owner(const std::string& owner);
    void clear();

    void dispatch_void(HookPhase phase);
    void dispatch_room(HookPhase phase, const RoomHookContext& ctx);

    bool has_event_hooks() const { return event_hook_count_.load(std::memory_order_relaxed) > 0; }
    bool matches_event(int32_t object_index, int32_t event_type, int32_t event_number) const;
    void dispatch_event(bool is_post, EventHookContext& ctx);

    void dispatch_builtin(BuiltinCallContext& ctx);
    void dispatch_yyc(BuiltinCallContext& ctx);

private:
    struct VoidEntry {
        uint64_t         id = 0;
        HookPhase        phase = HookPhase::StepPost;
        std::string      owner;
        VoidHookCallback cb;
    };

    struct RoomEntry {
        uint64_t         id = 0;
        HookPhase        phase = HookPhase::RoomStart;
        std::string      owner;
        RoomHookCallback cb;
    };

    struct EventEntry {
        uint64_t          id = 0;
        bool              is_post = false;
        int32_t           object_index = -3; // -3 (all) = wildcard
        int32_t           event_type = -1;   // < 0 = wildcard
        int32_t           event_number = -1; // < 0 = wildcard
        std::string       owner;
        EventHookCallback cb;
    };

    struct NamedCallEntry {
        uint64_t            id = 0;
        std::string         name;
        std::string         owner;
        BuiltinHookCallback cb;
    };

    static bool event_entry_matches(const EventEntry& e, int32_t obj_idx, int32_t ev_type, int32_t ev_num);
    void dispatch_call_chain(const std::vector<BuiltinHookCallback>& chain, BuiltinCallContext& ctx);

    IGMRuntime* runtime_ = nullptr;

    mutable std::mutex          mutex_;
    uint64_t                    next_id_ = 1;
    std::atomic<uint32_t>       event_hook_count_{0};
    std::vector<VoidEntry>      void_entries_;
    std::vector<RoomEntry>      room_entries_;
    std::vector<EventEntry>     event_entries_;
    std::vector<NamedCallEntry> builtin_entries_;
    std::vector<NamedCallEntry> yyc_entries_;
};

} // namespace gmml
