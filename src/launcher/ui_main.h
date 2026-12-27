#pragma once

#include "launcher/icon_cache.h"
#include "launcher/launcher_state.h"

#include <d3d11.h>
#include <windows.h>

namespace gmml {

class UiMain {
public:
    UiMain(LauncherState& state, HWND owner_hwnd, ID3D11Device* device);
    void render();
    void shutdown();

private:
    void build_default_dock_layout(unsigned int dockspace_id, float width, float height);
    void render_top_bar();
    void render_library_panel();
    void render_mods_tab();
    void render_marketplace_tab();
    void render_inspector_tab();
    void render_console_tab();
    void render_update_modal();

    std::wstring browse_for_exe();
    std::wstring browse_for_folder();
    std::wstring browse_for_mod_package();

    LauncherState& state_;
    HWND           owner_hwnd_ = nullptr;
    IconCache      icon_cache_;

    double         last_poll_time_ = 0.0;
    bool           auto_refresh_inspector_ = false;
    char           inst_filter_[128] = {};
    char           var_filter_[128] = {};
    std::string    selected_var_key_;
    char           var_name_[128] = {};
    char           var_value_[128] = {};
    int            var_array_idx_ = -1;
    char           global_name_[128] = "death";
    char           global_value_[128] = {};
    int            global_array_idx_ = -1;
    char           repl_input_[512] = {};
    bool           auto_scroll_console_ = true;

    // Game library search & sort view cache
    char                game_filter_[128] = {};
    std::string         cached_game_filter_;
    uint64_t            cached_games_version_ = 0;
    GameSortMode        cached_sort_mode_ = GameSortMode::Name;
    std::vector<size_t> visible_game_indices_;

    // Marketplace filter & settings popup state
    char           market_filter_[128] = {};
    int            market_status_filter_ = 0; // 0=All, 1=Updates, 2=Installed, 3=Not Installed
    char           market_url_buf_[512] = {};
    char           market_mirror_buf_[256] = {};
    bool           market_auto_fetched_ = false;

    // Mod removal confirmation popup state
    std::string    pending_remove_mod_id_;
    std::string    pending_remove_mod_name_;
    std::wstring   pending_remove_mod_dir_;
    bool           pending_remove_has_data_ = false;
    bool           pending_remove_delete_data_ = false;

    // Dockable window visibility & layout state
    bool           show_library_ = true;
    bool           show_mods_ = true;
    bool           show_marketplace_ = true;
    bool           show_inspector_ = true;
    bool           show_console_ = true;
    bool           reset_layout_ = false;
    bool           open_update_modal_ = false;
};

} // namespace gmml
