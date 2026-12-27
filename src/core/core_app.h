#pragma once

#include "common/ipc_channel.h"
#include "core/font_atlas.h"
#include "core/hook_bus.h"
#include "core/runtime.h"
#include "core/script/mod_manager.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <unordered_set>

namespace gmml {

class CoreApp {
public:
    static CoreApp& instance();

    bool initialize(void* dll_module);
    void shutdown();

    IGMRuntime* runtime() { return runtime_.get(); }
    FontAtlasManager& font_atlas() { return font_atlas_; }
    HookBus& hook_bus() { return hook_bus_; }
    ModManager& mod_manager() { return mod_manager_; }
    const std::wstring& root_dir() const { return root_dir_; }
    const std::wstring& mods_dir() const { return mods_dir_; }
    const std::wstring& data_dir() const { return data_dir_; }

    uint64_t frame_count() const { return frame_count_.load(); }
    void send_ipc(const nlohmann::json& msg);

private:
    CoreApp() = default;

    void on_step_pre();
    void on_step_post();
    void on_draw_world();
    void on_draw_gui();

    void on_ipc_connected();
    void on_ipc_message(const nlohmann::json& msg);
    void process_pending_ipc_on_main_thread();
    void handle_ipc_command_on_main_thread(const nlohmann::json& msg);

    void send_hello();
    void send_state_snapshot(uint64_t req_id = 0);

    // Save/restore GM global draw state around mod draw hooks.
    struct DrawStateSnapshot {
        bool   has_color = false;
        bool   has_alpha = false;
        bool   has_font = false;
        bool   has_halign = false;
        bool   has_valign = false;
        double color = 0.0;
        double alpha = 1.0;
        double font = -1.0;
        double halign = 0.0;
        double valign = 0.0;
        int32_t gmml_font = -1;
    };
    DrawStateSnapshot save_draw_state();
    void restore_draw_state(const DrawStateSnapshot& snap);

    void*                                          dll_module_ = nullptr;
    std::wstring                                   root_dir_;
    std::wstring                                   mods_dir_;
    std::wstring                                   data_dir_;
    std::optional<std::unordered_set<std::string>> enabled_mods_filter_;
    std::unique_ptr<IGMRuntime>                    runtime_;
    FontAtlasManager            font_atlas_;
    HookBus                     hook_bus_;
    ModManager                  mod_manager_;
    IpcServer                   ipc_;

    std::atomic<bool>           initialized_{false};
    std::atomic<bool>           mods_bootstrapped_{false};
    std::atomic<uint64_t>       frame_count_{0};
    int32_t                     last_room_id_ = -1;
    std::string                 last_room_name_;

    std::mutex                  ipc_queue_mutex_;
    std::queue<nlohmann::json>  ipc_queue_;

    std::mutex                  log_history_mutex_;
    std::deque<nlohmann::json>  log_history_;
};

} // namespace gmml
