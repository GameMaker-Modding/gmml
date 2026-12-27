#pragma once

#include "common/ipc_channel.h"
#include "common/pe_utils.h"
#include "common/registry.h"
#include "common/updater.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace gmml {

enum class GameSortMode : uint8_t {
    Name = 0,
    Recent = 1,
};

struct GameProfile {
    std::string                      name;
    std::string                      name_lower;
    std::string                      parent_lower;
    std::wstring                     exe_path;
    std::wstring                     path_key; // normalized lowercase path for O(1) dedup
    std::string                      launch_args;
    int64_t                          last_played = 0; // Unix timestamp (seconds), 0 = never played
    PeArch                           arch = PeArch::Unknown;
    GMRuntimeKind                    detected_kind = GMRuntimeKind::Unknown;
    std::unordered_set<std::string>  enabled_mods; // per-game enabled mod IDs (saved in gmml_launcher.json)
};

struct LocalModInfo {
    std::string  id;
    std::string  name;
    std::string  version;
    std::string  author;
    std::string  entry_file;
    std::wstring mod_dir;
    std::string  error;
};

struct RemoteModInfo {
    std::string id;
    std::string name;
    std::string version;
    std::string author;
    bool        enabled = true;
    bool        loaded = false;
    std::string error;
};

struct RemoteInstanceSummary {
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
    double      bbox[4] = {};
};

struct RemoteInstanceVar {
    std::string name;
    std::string display;
    std::string raw;
    int32_t     array_index = -1;
    bool        editable = true;
};

struct RemoteInstanceVarGroup {
    std::string                    name;
    std::vector<RemoteInstanceVar> vars;
};

struct RemoteInstanceDetail {
    bool                                valid = false;
    RemoteInstanceSummary               summary;
    std::vector<RemoteInstanceVarGroup> builtin_groups;
    std::vector<int32_t>                alarms;
    std::vector<RemoteInstanceVar>      custom_vars;
};

struct ConsoleLine {
    std::string level;
    std::string source;
    std::string message;
};

class LauncherState {
public:
    void initialize();
    void shutdown();

    void load_config();
    void save_config();
    bool add_game_profile(const std::wstring& exe_path, bool select_profile = false);
    void remove_game_profile(size_t index);
    size_t clear_game_profiles();
    void enqueue_folder_scan(const std::wstring& folder_path);
    void handle_dropped_paths(const std::vector<std::wstring>& paths);
    void refresh_local_mods();
    bool install_mod_archive(const std::wstring& archive_path);
    bool remove_local_mod(const std::string& mod_id, const std::wstring& mod_dir, bool remove_data);
    void set_game_mod_enabled(size_t game_index, const std::string& mod_id, bool enabled);
    void set_game_all_mods_enabled(size_t game_index, bool enabled);

    // Marketplace / Registry
    void refresh_marketplace();
    void install_marketplace_mod(const RegistryModEntry& entry);
    void cancel_marketplace_download();
    void set_registry_settings(const std::string& url, const std::string& mirror);

    // Launcher Update Check
    void check_for_updates(bool manual);
    void skip_update_version(const std::string& version);

    void launch_game(size_t index);
    void attach_pid(uint32_t pid);
    void stop_game();
    void poll_running_game();
    void disconnect();

    // IPC requests sent from UI
    void request_state();
    void request_instances(const std::string& filter);
    void request_inspect_instance(int32_t inst_id);
    void request_set_instance_var(int32_t inst_id, const std::string& name, const std::string& raw_val, int32_t arr_idx);
    void request_get_global_var(const std::string& name, int32_t arr_idx);
    void request_set_global_var(const std::string& name, const std::string& raw_val, int32_t arr_idx);
    void request_eval_js(const std::string& code);

    void push_log(const std::string& level, const std::string& source, const std::string& message);

    // Paths
    std::wstring bin_dir;
    std::wstring root_dir;
    std::wstring mods_dir;
    std::wstring data_dir;
    std::wstring config_path;
    std::wstring registry_cache_path;

    // Marketplace settings & state (guard with `mutex`)
    std::string                        registry_url = kDefaultRegistryUrl;
    std::string                        download_mirror;
    RegistryIndex                      registry_index;
    std::string                        registry_error;
    bool                               registry_loaded = false;
    std::string                        active_download_mod_id;

    // Launcher update check state (guard with `mutex`)
    std::string                        skipped_update_version;
    LauncherUpdateInfo                 update_info;
    bool                               update_checked = false;
    bool                               update_popup_pending = false;

    // Shared UI-visible state (guard with `mutex`)
    std::mutex mutex;
    std::vector<GameProfile>           games;
    int                                selected_game = -1;
    GameSortMode                       sort_mode = GameSortMode::Name;

    uint32_t                           connected_pid = 0;
    std::wstring                       running_exe_path;
    std::string                        connected_exe;
    std::string                        connected_runtime;
    std::string                        connected_arch;
    size_t                             builtin_count = 0;
    size_t                             yyc_func_count = 0;
    uint64_t                           frame_count = 0;
    double                             fps = 0.0;
    int32_t                            room_id = -1;
    std::string                        room_name;
    size_t                             instance_count = 0;
    bool                               step_hooked = false;
    bool                               draw_hooked = false;

    std::vector<LocalModInfo>          local_mods;
    std::vector<RemoteModInfo>         mods;
    std::vector<RemoteInstanceSummary> instances;
    RemoteInstanceDetail               selected_instance;
    std::string                        global_query_result;
    std::deque<ConsoleLine>            console_lines;

    bool     is_connected() const { return ipc_.is_connected(); }
    bool     is_game_running() const { return running_pid_.load() != 0 || ipc_.is_connected(); }
    bool     is_game_stopping() const { return stopping_.load(); }
    uint32_t running_pid() const { return running_pid_.load(); }
    bool     is_scanning() const { return bg_scanning_.load(); }
    size_t   scan_checked_count() const { return bg_scan_checked_.load(); }
    size_t   scan_added_count() const { return bg_scan_added_.load(); }
    uint64_t games_version() const { return games_version_.load(); }
    void     bump_games_version() { games_version_.fetch_add(1); }
    bool     is_registry_fetching() const { return registry_fetching_.load(); }
    bool     is_registry_installing() const { return registry_installing_.load(); }
    bool     is_update_checking() const { return update_checking_.load(); }
    uint64_t download_bytes() const { return dl_bytes_.load(); }
    uint64_t download_total() const { return dl_total_.load(); }

private:
    struct BgJob {
        enum class Kind { ScanFolder, BackfillMetadata, FetchRegistry, InstallRegistryMod, CheckUpdate };
        Kind                      kind = Kind::ScanFolder;
        uint64_t                  generation = 0;
        std::wstring              folder_path;
        std::vector<std::wstring> backfill_paths;
        RegistryModEntry          registry_entry;
        bool                      manual_update = false;
    };

    bool add_game_profile_preinspected(const std::wstring& exe_path, const PeFileInspection& info, bool select_profile);
    void bg_worker_loop();
    void run_folder_scan_job(const std::wstring& folder_path, uint64_t gen);
    void run_backfill_job(const std::vector<std::wstring>& paths, uint64_t gen);
    void run_fetch_registry_job();
    void run_install_registry_mod_job(const RegistryModEntry& entry);
    void run_check_update_job(bool manual);
    void clear_running_process_handle();
    void on_ipc_message(const nlohmann::json& msg);
    static nlohmann::json parse_user_value(const std::string& raw);

    IpcClient                     ipc_;
    std::atomic<uint64_t>         next_req_id_{1};
    void*                         running_process_ = nullptr; // HANDLE
    std::atomic<uint32_t>         running_pid_{0};
    std::atomic<bool>             stopping_{false};
    uint64_t                      stop_deadline_ms_ = 0;

    // Guarded by `mutex`
    std::unordered_set<std::wstring> game_path_keys_;

    // Background worker for folder scanning and legacy config metadata backfill
    std::mutex                    config_file_mutex_;
    std::mutex                    bg_mutex_;
    std::condition_variable       bg_cv_;
    std::deque<BgJob>             bg_jobs_;
    std::thread                   bg_thread_;
    std::atomic<bool>             bg_stop_{false};
    std::atomic<uint64_t>         library_gen_{1};
    std::atomic<uint64_t>         games_version_{1};
    std::atomic<bool>             bg_scanning_{false};
    std::atomic<size_t>           bg_scan_checked_{0};
    std::atomic<size_t>           bg_scan_added_{0};

    std::atomic<bool>             registry_fetching_{false};
    std::atomic<bool>             registry_installing_{false};
    std::atomic<bool>             update_checking_{false};
    std::atomic<uint64_t>         dl_bytes_{0};
    std::atomic<uint64_t>         dl_total_{0};
    std::atomic<bool>             dl_cancel_{false};
};

} // namespace gmml
