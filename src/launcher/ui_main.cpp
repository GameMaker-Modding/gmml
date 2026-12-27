#include "launcher/ui_main.h"

#include "common/http_client.h"
#include "common/log.h"

#include <commdlg.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <unordered_map>

namespace gmml {

UiMain::UiMain(LauncherState& state, HWND owner_hwnd, ID3D11Device* device)
    : state_(state), owner_hwnd_(owner_hwnd) {
    icon_cache_.initialize(device);
}

void UiMain::shutdown() {
    icon_cache_.shutdown();
}

std::wstring UiMain::browse_for_exe() {
    wchar_t file_buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = owner_hwnd_;
    ofn.lpstrFilter = L"GameMaker Executables (*.exe)\0*.exe\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = file_buf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        return file_buf;
    }
    return {};
}

std::wstring UiMain::browse_for_folder() {
    std::wstring result;
    IFileOpenDialog* dlg = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg));
    if (FAILED(hr) || !dlg) {
        return result;
    }

    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    dlg->SetTitle(L"Select Folder to Scan for GameMaker Games");

    if (SUCCEEDED(dlg->Show(owner_hwnd_))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

std::wstring UiMain::browse_for_mod_package() {
    wchar_t file_buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = owner_hwnd_;
    ofn.lpstrFilter = L"GMML Mod Packages (*.gmmod;*.zip)\0*.gmmod;*.zip\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = file_buf;
    ofn.nMaxFile    = MAX_PATH;
    ofn.lpstrTitle  = L"Install GMML Mod Package (.gmmod)";
    ofn.Flags       = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        return file_buf;
    }
    return {};
}

void UiMain::build_default_dock_layout(unsigned int dockspace_id, float width, float height) {
    ImGui::DockBuilderRemoveNode(dockspace_id);
    ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace_id, ImVec2(width, height));

    ImGuiID dock_main = dockspace_id;
    ImGuiID dock_left = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.27f, nullptr, &dock_main);
    ImGuiID dock_bottom = ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.30f, nullptr, &dock_main);

    ImGui::DockBuilderDockWindow("Game Library", dock_left);
    ImGui::DockBuilderDockWindow("Mods", dock_main);
    ImGui::DockBuilderDockWindow("Marketplace", dock_main);
    ImGui::DockBuilderDockWindow("Live Inspector", dock_main);
    ImGui::DockBuilderDockWindow("Console & REPL", dock_bottom);
    ImGui::DockBuilderFinish(dockspace_id);
}

void UiMain::render() {
    // Detect externally closed games, finish pending graceful stops, and upload newly decoded game icons.
    state_.poll_running_game();
    icon_cache_.pump_uploads();

    // Periodic state polling while connected to a game process.
    const double now = ImGui::GetTime();
    if (state_.is_connected() && now - last_poll_time_ >= 0.5) {
        last_poll_time_ = now;
        state_.request_state();
        if (auto_refresh_inspector_) {
            state_.request_instances(inst_filter_);
            std::lock_guard lock(state_.mutex);
            if (state_.selected_instance.valid) {
                state_.request_inspect_instance(state_.selected_instance.summary.id);
            }
        }
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::SetNextWindowViewport(vp->ID);

    constexpr ImGuiWindowFlags kHostFlags =
        ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
        ImGuiWindowFlags_NoSavedSettings;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("GMML DockHost", nullptr, kHostFlags);
    ImGui::PopStyleVar(3);

    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("View")) {
            ImGui::MenuItem("Game Library", nullptr, &show_library_);
            ImGui::MenuItem("Mods", nullptr, &show_mods_);
            ImGui::MenuItem("Marketplace", nullptr, &show_marketplace_);
            ImGui::MenuItem("Live Inspector", nullptr, &show_inspector_);
            ImGui::MenuItem("Console & REPL", nullptr, &show_console_);
            ImGui::Separator();
            if (ImGui::MenuItem("Reset Layout")) {
                show_library_     = true;
                show_mods_        = true;
                show_marketplace_ = true;
                show_inspector_   = true;
                show_console_     = true;
                reset_layout_     = true;
            }
            ImGui::EndMenu();
        }

        const bool checking_upd = state_.is_update_checking();
        if (ImGui::BeginMenu("Help")) {
            ImGui::BeginDisabled(checking_upd);
            if (ImGui::MenuItem(checking_upd ? "Checking for Updates..." : "Check for Updates...")) {
                state_.check_for_updates(true);
            }
            ImGui::EndDisabled();
            if (ImGui::MenuItem("Open GitHub Repository")) {
                ShellExecuteW(owner_hwnd_, L"open", utf8_to_wide(kGmmlRepoUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (ImGui::MenuItem("Open Releases Page")) {
                ShellExecuteW(owner_hwnd_, L"open", utf8_to_wide(kGmmlReleasesUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            ImGui::Separator();
#ifndef GMML_VERSION
#define GMML_VERSION "0.1.0"
#endif
            ImGui::BeginDisabled(true);
            ImGui::MenuItem("GMML v" GMML_VERSION);
            ImGui::EndDisabled();
            ImGui::EndMenu();
        }

        bool show_upd_badge = false;
        std::string badge_ver;
        {
            std::lock_guard lock(state_.mutex);
            if (state_.update_popup_pending) {
                state_.update_popup_pending = false;
                open_update_modal_ = true;
            }
            if (state_.update_info.ok && state_.update_info.update_available &&
                state_.update_info.latest_version != state_.skipped_update_version) {
                show_upd_badge = true;
                badge_ver = state_.update_info.latest_version;
            }
        }

        if (show_upd_badge) {
            const std::string badge = "Update Available: v" + badge_ver;
            const float btn_w = ImGui::CalcTextSize(badge.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f;
            const float avail = ImGui::GetContentRegionAvail().x;
            if (avail > btn_w) {
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - btn_w);
            }
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.52f, 0.28f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.64f, 0.36f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.12f, 0.42f, 0.22f, 1.0f));
            if (ImGui::SmallButton(badge.c_str())) {
                open_update_modal_ = true;
            }
            ImGui::PopStyleColor(3);
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("GMML v%s is available (current: v%s). Click for details.",
                                  badge_ver.c_str(), GMML_VERSION);
            }
        }
        ImGui::EndMenuBar();
    }

    // Status strip pinned above the DockSpace.
    const float status_h = ImGui::GetFrameHeight() + 10.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 5.0f));
    ImGui::BeginChild("StatusBar", ImVec2(0.0f, status_h), ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    render_top_bar();
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::Separator();

    const ImGuiID dockspace_id = ImGui::GetID("GMML_DockSpace");
    const ImVec2 dock_avail = ImGui::GetContentRegionAvail();
    bool focus_mods_after_reset = false;
    if (reset_layout_ || ImGui::DockBuilderGetNode(dockspace_id) == nullptr) {
        build_default_dock_layout(dockspace_id, std::max(dock_avail.x, 200.0f), std::max(dock_avail.y, 200.0f));
        reset_layout_ = false;
        focus_mods_after_reset = true;
    }

    ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_None);
    render_update_modal();
    ImGui::End();

    if (show_library_) {
        if (ImGui::Begin("Game Library", &show_library_)) {
            render_library_panel();
        }
        ImGui::End();
    }

    if (show_mods_) {
        if (ImGui::Begin("Mods", &show_mods_)) {
            render_mods_tab();
        }
        ImGui::End();
    }

    if (show_marketplace_) {
        if (ImGui::Begin("Marketplace", &show_marketplace_)) {
            render_marketplace_tab();
        }
        ImGui::End();
    }

    if (show_inspector_) {
        if (ImGui::Begin("Live Inspector", &show_inspector_)) {
            render_inspector_tab();
        }
        ImGui::End();
    }

    if (show_console_) {
        if (ImGui::Begin("Console & REPL", &show_console_)) {
            render_console_tab();
        }
        ImGui::End();
    }

    if (focus_mods_after_reset && show_mods_) {
        ImGui::SetWindowFocus("Mods");
    }
}

void UiMain::render_update_modal() {
    if (open_update_modal_) {
        ImGui::OpenPopup("GMML Update");
        open_update_modal_ = false;
    }

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("GMML Update", nullptr,
                                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        return;
    }

    LauncherUpdateInfo info;
    std::string mirror;
    {
        std::lock_guard lock(state_.mutex);
        info   = state_.update_info;
        mirror = state_.download_mirror;
    }

    bool want_retry = false;
    std::string skip_ver;

    if (!info.ok) {
        ImGui::TextColored(ImVec4(1.0f, 0.40f, 0.40f, 1.0f), "Failed to check for updates.");
        ImGui::Spacing();
        ImGui::PushTextWrapPos(440.0f);
        ImGui::TextUnformatted(info.error.empty() ? "Unknown network error." : info.error.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button("Retry", ImVec2(100.0f, 0.0f))) {
            want_retry = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Open Releases Page")) {
            ShellExecuteW(owner_hwnd_, L"open", utf8_to_wide(kGmmlReleasesUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(90.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        }
    } else if (info.update_available) {
        ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.50f, 1.0f), "A new version of GMML is available!");
        ImGui::Spacing();
        ImGui::Text("Current version: v%s", info.current_version.c_str());
        ImGui::Text("Latest version:  v%s", info.latest_version.c_str());
        if (info.published_at.size() >= 10) {
            ImGui::TextDisabled("Released: %s", info.published_at.substr(0, 10).c_str());
        }

        if (!info.release_notes.empty()) {
            ImGui::Spacing();
            ImGui::TextDisabled("Release Notes:");
            ImGui::BeginChild("UpdateNotesScroll", ImVec2(460.0f, 180.0f), ImGuiChildFlags_Borders);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(info.release_notes.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndChild();
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (!info.download_url.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.52f, 0.28f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.64f, 0.36f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.12f, 0.42f, 0.22f, 1.0f));
            if (ImGui::Button("Download ZIP")) {
                const std::string dl = apply_download_mirror(info.download_url, mirror);
                ShellExecuteW(owner_hwnd_, L"open", utf8_to_wide(dl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            ImGui::PopStyleColor(3);
            if (ImGui::IsItemHovered() && info.download_size_bytes > 0) {
                const double mb = static_cast<double>(info.download_size_bytes) / (1024.0 * 1024.0);
                ImGui::SetTooltip("Open portable ZIP download in browser (%.2f MB)", mb);
            }
            ImGui::SameLine();
        }

        if (ImGui::Button("Open Release Page")) {
            const std::string url = info.release_url.empty() ? std::string(kGmmlReleasesUrl) : info.release_url;
            ShellExecuteW(owner_hwnd_, L"open", utf8_to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::SameLine();
        if (ImGui::Button("Skip This Version")) {
            skip_ver = info.latest_version;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(80.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        }
    } else {
        ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.50f, 1.0f), "You are up to date!");
        ImGui::Spacing();
        ImGui::Text("Current version: GMML v%s", info.current_version.c_str());
        if (!info.has_release) {
            ImGui::TextDisabled("No official GitHub Release has been published yet.");
        } else if (!info.latest_version.empty()) {
            ImGui::TextDisabled("Latest release: v%s", info.latest_version.c_str());
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if (ImGui::Button("Open Releases Page")) {
            ShellExecuteW(owner_hwnd_, L"open", utf8_to_wide(kGmmlReleasesUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(90.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        }
    }

    ImGui::EndPopup();

    if (!skip_ver.empty()) {
        state_.skip_update_version(skip_ver);
    }
    if (want_retry) {
        state_.check_for_updates(true);
    }
}

void UiMain::render_top_bar() {
    bool want_disconnect = false;
    uint32_t want_reconnect_pid = 0;
    {
        std::lock_guard lock(state_.mutex);
        const bool connected = state_.is_connected();
        const bool running   = state_.is_game_running();
        const bool stopping  = state_.is_game_stopping();
        const uint32_t rpid  = state_.running_pid();

        if (stopping) {
            ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.30f, 1.0f), "[STOPPING]");
            ImGui::SameLine();
            ImGui::Text("Stopping game process (PID %u)...", rpid);
        } else if (connected) {
            ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.50f, 1.0f), "[CONNECTED]");
            ImGui::SameLine();
            ImGui::Text("PID %u | %s | %s (%s) | Room: %s (%d) | FPS: %.0f | Frame: %llu | Builtins: %zu | YYC: %zu",
                        state_.connected_pid,
                        state_.connected_exe.c_str(),
                        state_.connected_runtime.c_str(),
                        state_.connected_arch.c_str(),
                        state_.room_name.c_str(),
                        state_.room_id,
                        state_.fps,
                        static_cast<unsigned long long>(state_.frame_count),
                        state_.builtin_count,
                        state_.yyc_func_count);
            ImGui::SameLine();
            if (ImGui::SmallButton("Disconnect")) {
                want_disconnect = true;
            }
        } else if (running && rpid != 0) {
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.30f, 1.0f), "[RUNNING]");
            ImGui::SameLine();
            ImGui::Text("PID %u (IPC disconnected)", rpid);
            ImGui::SameLine();
            if (ImGui::SmallButton("Reconnect")) {
                want_reconnect_pid = rpid;
            }
        } else {
            ImGui::TextColored(ImVec4(0.75f, 0.75f, 0.80f, 1.0f), "[IDLE]");
            ImGui::SameLine();
            ImGui::Text("Select a GameMaker executable on the left and click Launch with GMML.");
        }
    }
    if (want_disconnect) {
        state_.disconnect();
    } else if (want_reconnect_pid != 0) {
        state_.attach_pid(want_reconnect_pid);
    }
}

void UiMain::render_library_panel() {
    std::wstring selected_exe_path;
    {
        std::lock_guard lock(state_.mutex);
        if (state_.selected_game >= 0 && state_.selected_game < static_cast<int>(state_.games.size())) {
            selected_exe_path = state_.games[static_cast<size_t>(state_.selected_game)].exe_path;
        }
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, style.FramePadding.y));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f, style.ItemSpacing.y));

    if (ImGui::Button("Add Game...")) {
        auto exe = browse_for_exe();
        if (!exe.empty()) {
            if (state_.add_game_profile(exe, true)) {
                state_.save_config();
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Add Folder...")) {
        auto folder = browse_for_folder();
        if (!folder.empty()) {
            state_.enqueue_folder_scan(folder);
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(selected_exe_path.empty());
    if (ImGui::Button("Open Explorer")) {
        std::error_code ec;
        std::filesystem::path p(selected_exe_path);
        if (std::filesystem::exists(p, ec)) {
            const std::wstring args = L"/select,\"" + p.wstring() + L"\"";
            ShellExecuteW(owner_hwnd_, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        } else if (std::filesystem::is_directory(p.parent_path(), ec)) {
            ShellExecuteW(owner_hwnd_, L"open", p.parent_path().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else {
            state_.push_log("WARN", "Launcher", "Game path no longer exists: " + wide_to_utf8(selected_exe_path));
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Show selected game in File Explorer");
    }
    ImGui::EndDisabled();

    ImGui::PopStyleVar(2);
    if (state_.is_scanning()) {
        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.30f, 1.0f), "Scanning folder... (%zu checked, +%zu added)",
                           state_.scan_checked_count(), state_.scan_added_count());
    }

    // Search filter + Sort selector row
    bool sort_changed = false;
    {
        GameSortMode current_sort = GameSortMode::Name;
        {
            std::lock_guard lock(state_.mutex);
            current_sort = state_.sort_mode;
        }
        const float sort_w   = 88.0f;
        const bool has_filt  = (game_filter_[0] != '\0');
        const float clear_w  = has_filt ? 28.0f : 0.0f;
        const float sp       = ImGui::GetStyle().ItemSpacing.x;
        const float search_w = std::max(60.0f, ImGui::GetContentRegionAvail().x - sort_w - sp - (has_filt ? (clear_w + sp) : 0.0f));

        ImGui::SetNextItemWidth(search_w);
        ImGui::InputTextWithHint("##game_search", "Search games...", game_filter_, sizeof(game_filter_));
        if (has_filt) {
            ImGui::SameLine();
            if (ImGui::Button("X##clear_gs", ImVec2(clear_w, 0.0f))) {
                game_filter_[0] = '\0';
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Clear search");
            }
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(sort_w);
        static constexpr const char* kSortLabels[] = {"Name", "Recent"};
        int sort_idx = (current_sort == GameSortMode::Recent) ? 1 : 0;
        if (ImGui::Combo("##game_sort", &sort_idx, kSortLabels, IM_ARRAYSIZE(kSortLabels))) {
            std::lock_guard lock(state_.mutex);
            state_.sort_mode = (sort_idx == 1) ? GameSortMode::Recent : GameSortMode::Name;
            state_.bump_games_version();
            sort_changed = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Sort order: Name (A-Z) or Recently Played");
        }
    }
    if (sort_changed) {
        state_.save_config();
    }

    ImGui::Spacing();

    int launch_idx = -1;
    int remove_idx = -1;
    bool want_stop = false;
    {
        std::lock_guard lock(state_.mutex);
        const bool running  = state_.is_game_running();
        const bool stopping = state_.is_game_stopping();

        // Rebuild filtered + sorted index list only when library, sort mode, or search text changes.
        const uint64_t ver = state_.games_version();
        const std::string cur_filter(game_filter_);
        if (ver != cached_games_version_ || state_.sort_mode != cached_sort_mode_ || cur_filter != cached_game_filter_) {
            cached_games_version_ = ver;
            cached_sort_mode_     = state_.sort_mode;
            cached_game_filter_   = cur_filter;

            std::string filter_low = cur_filter;
            for (char& c : filter_low) {
                if (static_cast<unsigned char>(c) < 128) {
                    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
            }

            visible_game_indices_.clear();
            visible_game_indices_.reserve(state_.games.size());
            for (size_t i = 0; i < state_.games.size(); ++i) {
                const auto& g = state_.games[i];
                if (filter_low.empty() ||
                    g.name_lower.find(filter_low) != std::string::npos ||
                    g.parent_lower.find(filter_low) != std::string::npos) {
                    visible_game_indices_.push_back(i);
                }
            }

            const GameSortMode mode = state_.sort_mode;
            std::sort(visible_game_indices_.begin(), visible_game_indices_.end(),
                      [&](size_t a_idx, size_t b_idx) {
                          const auto& a = state_.games[a_idx];
                          const auto& b = state_.games[b_idx];
                          if (mode == GameSortMode::Recent && a.last_played != b.last_played) {
                              return a.last_played > b.last_played;
                          }
                          if (a.name_lower != b.name_lower) {
                              return a.name_lower < b.name_lower;
                          }
                          return a.path_key < b.path_key;
                      });
        }

        const float list_footer_h =
            ImGui::GetFrameHeightWithSpacing() * 2.0f + 32.0f + ImGui::GetStyle().ItemSpacing.y * 2.0f;
        ImGui::BeginChild("GameList", ImVec2(0.0f, -list_footer_h), ImGuiChildFlags_Borders);
        if (state_.games.empty()) {
            ImGui::TextWrapped("No games added yet. Click Add Game / Add Folder above, or drag & drop .exe files or folders into this window.");
        } else if (visible_game_indices_.empty()) {
            ImGui::TextDisabled("No games match \"%s\".", game_filter_);
        } else {
            const float row_h      = std::max(ImGui::GetTextLineHeight() + 2.0f, 20.0f);
            const float icon_sz    = 18.0f;
            const float icon_x_off = 2.0f;
            const float icon_pad   = 6.0f;
            ImDrawList* dl         = ImGui::GetWindowDrawList();

            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(visible_game_indices_.size()), row_h + ImGui::GetStyle().ItemSpacing.y);
            while (clipper.Step()) {
                for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                    const size_t gi = visible_game_indices_[static_cast<size_t>(row)];
                    const auto& g = state_.games[gi];
                    const bool selected = (state_.selected_game == static_cast<int>(gi));
                    const bool is_running_entry =
                        running && !state_.running_exe_path.empty() && g.exe_path == state_.running_exe_path;

                    const ImVec2 row_pos = ImGui::GetCursorScreenPos();
                    char id_buf[32];
                    std::snprintf(id_buf, sizeof(id_buf), "##game%zu", gi);
                    if (ImGui::Selectable(id_buf, selected, ImGuiSelectableFlags_None, ImVec2(0.0f, row_h))) {
                        state_.selected_game = static_cast<int>(gi);
                    }
                    const ImVec2 item_max = ImGui::GetItemRectMax();

                    if (ImGui::IsItemHovered()) {
                        char played_buf[64] = {};
                        if (g.last_played > 0) {
                            const std::time_t tt = static_cast<std::time_t>(g.last_played);
                            std::tm local_tm{};
                            if (localtime_s(&local_tm, &tt) == 0) {
                                std::strftime(played_buf, sizeof(played_buf), "\nLast played: %Y-%m-%d %H:%M", &local_tm);
                            }
                        }
                        if (is_running_entry) {
                            ImGui::SetTooltip("Running (PID %u)\n%s | %s%s\n%s",
                                              state_.running_pid(),
                                              pe_arch_name(g.arch),
                                              gm_runtime_kind_name(g.detected_kind),
                                              played_buf,
                                              wide_to_utf8(g.exe_path).c_str());
                        } else {
                            ImGui::SetTooltip("%s | %s%s\n%s",
                                              pe_arch_name(g.arch),
                                              gm_runtime_kind_name(g.detected_kind),
                                              played_buf,
                                              wide_to_utf8(g.exe_path).c_str());
                        }
                    }

                    const float icon_x = row_pos.x + icon_x_off;
                    const float icon_y = row_pos.y + (row_h - icon_sz) * 0.5f;
                    if (ID3D11ShaderResourceView* srv = icon_cache_.get_icon(g.exe_path, g.path_key)) {
                        const ImTextureRef tex_ref(static_cast<ImTextureID>(reinterpret_cast<uintptr_t>(srv)));
                        dl->AddImage(tex_ref, ImVec2(icon_x, icon_y),
                                     ImVec2(icon_x + icon_sz, icon_y + icon_sz));
                    }

                    const ImU32 text_col = is_running_entry
                                               ? IM_COL32(89, 235, 128, 255)
                                               : ImGui::GetColorU32(ImGuiCol_Text);
                    const float text_x = icon_x + icon_sz + icon_pad;
                    const float text_y = row_pos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f;
                    const ImVec4 clip_rect(text_x, row_pos.y, item_max.x, item_max.y);
                    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(text_x, text_y),
                                text_col, g.name.c_str(), nullptr, 0.0f, &clip_rect);
                }
            }
        }
        ImGui::EndChild();

        const bool has_sel = (state_.selected_game >= 0 && state_.selected_game < static_cast<int>(state_.games.size()));
        ImGui::BeginDisabled(!has_sel);
        char args_buf[256] = {};
        if (has_sel) {
            std::snprintf(args_buf, sizeof(args_buf), "%s", state_.games[static_cast<size_t>(state_.selected_game)].launch_args.c_str());
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::InputTextWithHint("##launch_args", "Optional CLI args (e.g. -launch)", args_buf, sizeof(args_buf))) {
            if (has_sel) {
                state_.games[static_cast<size_t>(state_.selected_game)].launch_args = args_buf;
            }
        }
        ImGui::EndDisabled();

        if (stopping) {
            ImGui::BeginDisabled(true);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.55f, 0.22f, 0.22f, 1.0f));
            ImGui::Button("Stopping...", ImVec2(-1.0f, 32.0f));
            ImGui::PopStyleColor();
            ImGui::EndDisabled();
        } else if (running) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.20f, 0.20f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.27f, 0.27f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.58f, 0.14f, 0.14f, 1.0f));
            if (ImGui::Button("Stop Game", ImVec2(-1.0f, 32.0f))) {
                want_stop = true;
            }
            ImGui::PopStyleColor(3);
        } else {
            ImGui::BeginDisabled(!has_sel);
            if (ImGui::Button("Launch with GMML", ImVec2(-1.0f, 32.0f))) {
                launch_idx = state_.selected_game;
            }
            ImGui::EndDisabled();
        }

        const float half_w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
        ImGui::BeginDisabled(!has_sel);
        if (ImGui::Button("Remove Selected", ImVec2(half_w, 0.0f))) {
            remove_idx = state_.selected_game;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(state_.games.empty());
        if (ImGui::Button("Clear List...", ImVec2(-1.0f, 0.0f))) {
            ImGui::OpenPopup("Clear Game Library?");
        }
        ImGui::EndDisabled();
    }

    bool want_clear_all = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Clear Game Library?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        size_t total_games = 0;
        {
            std::lock_guard lock(state_.mutex);
            total_games = state_.games.size();
        }
        ImGui::Text("Remove all %zu game(s) from the library?", total_games);
        ImGui::TextDisabled("This only clears the list and does not delete any files on disk.");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.20f, 0.20f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.27f, 0.27f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.58f, 0.14f, 0.14f, 1.0f));
        if (ImGui::Button("Clear All", ImVec2(120.0f, 0.0f))) {
            want_clear_all = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(3);

        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (want_clear_all) {
        state_.clear_game_profiles();
        state_.save_config();
    }
    if (remove_idx >= 0) {
        state_.remove_game_profile(static_cast<size_t>(remove_idx));
        state_.save_config();
    }
    if (want_stop) {
        state_.stop_game();
    } else if (launch_idx >= 0) {
        state_.launch_game(static_cast<size_t>(launch_idx));
    }
}

void UiMain::render_mods_tab() {
    if (ImGui::Button("Install .gmmod...")) {
        auto pkg = browse_for_mod_package();
        if (!pkg.empty()) {
            state_.install_mod_archive(pkg);
        }
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Install or update a mod from a .gmmod / .zip package (you can also drag & drop .gmmod onto the window)");
    }
    ImGui::SameLine();
    if (ImGui::Button("Open Mods")) {
        ShellExecuteW(owner_hwnd_, L"open", state_.mods_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine();
    if (ImGui::Button("Open Data")) {
        std::error_code ec;
        std::filesystem::create_directories(state_.data_dir, ec);
        ShellExecuteW(owner_hwnd_, L"open", state_.data_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) {
        state_.refresh_local_mods();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", wide_to_utf8(state_.mods_dir).c_str());

    const bool connected = state_.is_connected();
    const bool running   = state_.is_game_running();

    int sel_idx = -1;
    std::string sel_game_name;
    bool sel_is_running = false;
    std::unordered_set<std::string> sel_enabled_mods;
    std::vector<LocalModInfo> local_mods_copy;
    std::unordered_map<std::string, RemoteModInfo> remote_by_id;

    {
        std::lock_guard lock(state_.mutex);
        sel_idx = state_.selected_game;
        if (sel_idx >= 0 && sel_idx < static_cast<int>(state_.games.size())) {
            const auto& g = state_.games[static_cast<size_t>(sel_idx)];
            sel_game_name    = g.name;
            sel_enabled_mods = g.enabled_mods;
            sel_is_running   = running && !state_.running_exe_path.empty() && g.exe_path == state_.running_exe_path;
        }
        local_mods_copy = state_.local_mods;
        if (sel_is_running && connected) {
            for (const auto& rm : state_.mods) {
                remote_by_id[rm.id] = rm;
            }
        }
    }

    bool want_enable_all  = false;
    bool want_disable_all = false;
    if (sel_idx < 0) {
        ImGui::TextDisabled("Select a game in Game Library to configure its mods before launching.");
    } else {
        ImGui::Text("Target Game: %s", sel_game_name.c_str());
        if (sel_is_running) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.30f, 1.0f), "(Running - stop game to change mods)");
        } else if (!local_mods_copy.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Enable All")) {
                want_enable_all = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Disable All")) {
                want_disable_all = true;
            }
        }
    }
    ImGui::Separator();

    std::vector<std::pair<std::string, bool>> toggles;
    bool open_remove_popup = false;

    if (local_mods_copy.empty()) {
        ImGui::TextDisabled("No mods found in mods/. Click 'Install .gmmod...' or drag & drop a .gmmod file here.");
    } else if (ImGui::BeginTable("ModsTable", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Enabled", ImGuiTableColumnFlags_WidthFixed, 62.0f);
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Version", ImGuiTableColumnFlags_WidthFixed, 72.0f);
        ImGui::TableSetupColumn("Author", ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableSetupColumn("Status");
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 118.0f);
        ImGui::TableHeadersRow();

        const bool can_edit = (sel_idx >= 0) && !sel_is_running;
        for (const auto& m : local_mods_copy) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            bool en = (sel_idx >= 0) && (sel_enabled_mods.find(m.id) != sel_enabled_mods.end());
            ImGui::BeginDisabled(!can_edit || !m.error.empty());
            if (ImGui::Checkbox(("##en_" + m.id).c_str(), &en)) {
                toggles.emplace_back(m.id, en);
            }
            ImGui::EndDisabled();

            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%s (%s)", m.name.c_str(), m.id.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(m.version.c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(m.author.c_str());
            ImGui::TableSetColumnIndex(4);

            if (!m.error.empty()) {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s", m.error.c_str());
            } else if (sel_is_running && connected) {
                auto it = remote_by_id.find(m.id);
                if (it != remote_by_id.end()) {
                    if (!it->second.error.empty()) {
                        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "Error: %s", it->second.error.c_str());
                    } else if (it->second.loaded) {
                        ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.50f, 1.0f), "Loaded");
                    } else if (it->second.enabled) {
                        ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.30f, 1.0f), "Pending");
                    } else {
                        ImGui::TextDisabled("Disabled");
                    }
                } else {
                    ImGui::TextDisabled("Not loaded");
                }
            } else if (sel_idx >= 0) {
                if (en) {
                    ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.50f, 1.0f), "Enabled");
                } else {
                    ImGui::TextDisabled("Disabled");
                }
            } else {
                ImGui::TextDisabled("-");
            }

            ImGui::TableSetColumnIndex(5);
            const bool can_open_data = !state_.data_dir.empty() && is_safe_mod_id(m.id);
            ImGui::BeginDisabled(!can_open_data);
            if (ImGui::SmallButton(("Data##data_" + m.id).c_str())) {
                const auto mod_data_dir = std::filesystem::path(state_.data_dir) / utf8_to_wide(m.id);
                std::error_code ec;
                std::filesystem::create_directories(mod_data_dir, ec);
                ShellExecuteW(owner_hwnd_, L"open", mod_data_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("Open data/%s/ in Explorer", m.id.c_str());
            }
            ImGui::EndDisabled();

            ImGui::SameLine();
            ImGui::BeginDisabled(running || m.mod_dir.empty());
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.20f, 0.20f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.76f, 0.27f, 0.27f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.50f, 0.14f, 0.14f, 1.0f));
            if (ImGui::SmallButton(("Remove##rm_" + m.id).c_str())) {
                pending_remove_mod_id_      = m.id;
                pending_remove_mod_name_    = m.name.empty() ? m.id : m.name;
                pending_remove_mod_dir_     = m.mod_dir;
                pending_remove_delete_data_ = false;
                pending_remove_has_data_    = false;
                if (!state_.data_dir.empty() && is_safe_mod_id(m.id)) {
                    std::error_code ec;
                    pending_remove_has_data_ =
                        std::filesystem::exists(std::filesystem::path(state_.data_dir) / utf8_to_wide(m.id), ec) && !ec;
                }
                open_remove_popup = true;
            }
            ImGui::PopStyleColor(3);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("%s", running
                                            ? "Stop the running game before removing a mod"
                                            : "Remove this mod from mods/");
            }
            ImGui::EndDisabled();
        }
        ImGui::EndTable();
    }

    if (open_remove_popup) {
        ImGui::OpenPopup("Remove Mod?");
    }

    bool confirm_remove = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Remove Mod?", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::Text("Remove mod \"%s\" (%s)?", pending_remove_mod_name_.c_str(), pending_remove_mod_id_.c_str());
        ImGui::TextDisabled("Folder: %s", wide_to_utf8(pending_remove_mod_dir_).c_str());
        ImGui::Spacing();
        if (pending_remove_has_data_) {
            std::string chk_label = "Also delete user data (data/" + pending_remove_mod_id_ + "/)";
            ImGui::Checkbox(chk_label.c_str(), &pending_remove_delete_data_);
            ImGui::TextDisabled("Leave unchecked to keep saved configs and statistics.");
        } else {
            ImGui::TextDisabled("This permanently deletes the mod folder from mods/.");
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.20f, 0.20f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.27f, 0.27f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.58f, 0.14f, 0.14f, 1.0f));
        if (ImGui::Button("Remove", ImVec2(120.0f, 0.0f))) {
            confirm_remove = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor(3);

        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (confirm_remove) {
        state_.remove_local_mod(pending_remove_mod_id_, pending_remove_mod_dir_, pending_remove_delete_data_);
    }

    if (sel_idx >= 0 && !sel_is_running) {
        if (want_enable_all) {
            state_.set_game_all_mods_enabled(static_cast<size_t>(sel_idx), true);
        } else if (want_disable_all) {
            state_.set_game_all_mods_enabled(static_cast<size_t>(sel_idx), false);
        }
        for (const auto& [id, en] : toggles) {
            state_.set_game_mod_enabled(static_cast<size_t>(sel_idx), id, en);
        }
    }
}

void UiMain::render_inspector_tab() {
    const bool connected = state_.is_connected();
    ImGui::BeginDisabled(!connected);

    ImGui::SetNextItemWidth(220.0f);
    ImGui::InputTextWithHint("##obj_filter", "Filter by object name...", inst_filter_, sizeof(inst_filter_));
    ImGui::SameLine();
    if (ImGui::Button("Refresh Instances")) {
        state_.request_instances(inst_filter_);
    }
    ImGui::SameLine();
    ImGui::Checkbox("Auto-refresh (0.5s)", &auto_refresh_inspector_);

    // Split left (instance list) / right (selected instance details)
    const float global_bar_h =
        ImGui::GetTextLineHeightWithSpacing() * 2.0f + ImGui::GetFrameHeightWithSpacing() + 20.0f;
    const float list_w = std::clamp(ImGui::GetContentRegionAvail().x * 0.40f, 180.0f, 380.0f);
    int32_t clicked_inst = -1;
    ImGui::BeginChild("InstListPane", ImVec2(list_w, -global_bar_h), ImGuiChildFlags_Borders);
    {
        std::lock_guard lock(state_.mutex);
        if (ImGui::BeginTable("InstTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn("ID", ImGuiTableColumnFlags_WidthFixed, 68.0f);
            ImGui::TableSetupColumn("Object");
            ImGui::TableSetupColumn("X", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableSetupColumn("Y", ImGuiTableColumnFlags_WidthFixed, 60.0f);
            ImGui::TableHeadersRow();

            for (const auto& inst : state_.instances) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                const bool sel = state_.selected_instance.valid && state_.selected_instance.summary.id == inst.id;
                char id_buf[32];
                std::snprintf(id_buf, sizeof(id_buf), "%d##i", inst.id);
                if (ImGui::Selectable(id_buf, sel, ImGuiSelectableFlags_SpanAllColumns)) {
                    clicked_inst = inst.id;
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(inst.object_name.c_str());
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.1f", inst.x);
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%.1f", inst.y);
            }
            ImGui::EndTable();
        }
    }
    ImGui::EndChild();

    if (clicked_inst >= 0) {
        state_.request_inspect_instance(clicked_inst);
    }

    ImGui::SameLine();

    int32_t set_target_id = -1;
    ImGui::BeginChild("InstDetailPane", ImVec2(0.0f, -global_bar_h), ImGuiChildFlags_Borders);
    {
        std::lock_guard lock(state_.mutex);
        if (!state_.selected_instance.valid) {
            ImGui::TextDisabled("Select an instance to inspect its Built-in and Local variables.");
        } else {
            const auto& d = state_.selected_instance;
            const auto& s = d.summary;

            ImGui::Text("%s", s.object_name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("(ID: %d, Obj: %d)", s.id, s.object_index);

            const bool has_filter = (var_filter_[0] != '\0');
            const float clear_w = has_filter ? 48.0f : 0.0f;
            ImGui::SetNextItemWidth(has_filter ? -(clear_w + ImGui::GetStyle().ItemSpacing.x) : -1.0f);
            ImGui::InputTextWithHint("##var_filter", "Filter variables...", var_filter_, sizeof(var_filter_));
            if (has_filter) {
                ImGui::SameLine();
                if (ImGui::Button("Clear##vf", ImVec2(clear_w, 0.0f))) {
                    var_filter_[0] = '\0';
                }
            }
            ImGui::Separator();

            std::string filter_lower(var_filter_);
            for (char& c : filter_lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            const bool filtering = !filter_lower.empty();

            auto matches_filter = [&](const std::string& label) -> bool {
                if (!filtering) return true;
                std::string low = label;
                for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                return low.find(filter_lower) != std::string::npos;
            };

            auto select_var_for_edit = [&](const RemoteInstanceVar& rv, const std::string& row_key) {
                selected_var_key_ = row_key;
                if (rv.editable) {
                    std::snprintf(var_name_, sizeof(var_name_), "%s", rv.name.c_str());
                    var_array_idx_ = rv.array_index;
                    std::snprintf(var_value_, sizeof(var_value_), "%s", rv.raw.c_str());
                }
            };

            constexpr ImGuiTableFlags kVarTableFlags =
                ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_BordersOuter |
                ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX;

            auto emit_var_row = [&](const char* id_prefix, const RemoteInstanceVar& rv, const std::string& row_key,
                                    bool highlight_active = false) {
                const bool is_sel = (selected_var_key_ == row_key);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                const std::string label = row_key + ":##" + id_prefix + "_" + row_key;
                if (ImGui::Selectable(label.c_str(), is_sel, ImGuiSelectableFlags_SpanAllColumns)) {
                    select_var_for_edit(rv, row_key);
                }
                if (!rv.editable && ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Read-only built-in variable");
                }

                ImGui::TableSetColumnIndex(1);
                if (highlight_active) {
                    ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.50f, 1.0f), "%s", rv.display.c_str());
                } else if (!rv.editable) {
                    ImGui::TextDisabled("%s", rv.display.c_str());
                } else {
                    ImGui::TextUnformatted(rv.display.c_str());
                }
            };

            const float footer_h = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() + 10.0f;
            // Scrollable two-section variable area (keeps the Edit Variable bar pinned below).
            ImGui::BeginChild("InstVarsScroll", ImVec2(0.0f, -footer_h), ImGuiChildFlags_None);

            // 1. Built-in Variables (single GM8-debugger-style table with thin section dividers)
            {
                size_t visible_builtin = 0;
                for (const auto& grp : d.builtin_groups) {
                    for (const auto& rv : grp.vars) {
                        if (matches_filter(rv.name)) ++visible_builtin;
                    }
                }
                bool any_alarm_match = false;
                for (size_t i = 0; i < d.alarms.size(); ++i) {
                    if (matches_filter("alarm[" + std::to_string(i) + "]")) {
                        any_alarm_match = true;
                        break;
                    }
                }
                if (any_alarm_match) ++visible_builtin;

                if (!filtering || visible_builtin > 0) {
                    if (filtering) {
                        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
                    }
                    if (ImGui::CollapsingHeader("Built-in###grp_builtin", ImGuiTreeNodeFlags_DefaultOpen)) {
                        if (ImGui::BeginTable("VarTbl_Builtin", 2, kVarTableFlags)) {
                            ImGui::TableSetupColumn("Variable", ImGuiTableColumnFlags_WidthStretch, 0.44f);
                            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.56f);

                            for (const auto& grp : d.builtin_groups) {
                                for (const auto& rv : grp.vars) {
                                    if (!matches_filter(rv.name)) continue;
                                    emit_var_row("bi", rv, rv.name);
                                }
                            }

                            // Alarms inside Built-in: show active alarms (or all matching alarms when filtering),
                            // or a single compact summary row when all 12 are -1.
                            if (!d.alarms.empty() && any_alarm_match) {
                                int active_count = 0;
                                for (int32_t a : d.alarms) {
                                    if (a >= 0) ++active_count;
                                }
                                if (!filtering && active_count == 0) {
                                    RemoteInstanceVar summary_alarm;
                                    summary_alarm.name        = "alarm";
                                    summary_alarm.display     = "(all -1)";
                                    summary_alarm.raw         = "-1";
                                    summary_alarm.array_index = 0;
                                    summary_alarm.editable    = true;
                                    const bool is_sel = (selected_var_key_ == "alarm[0..11]");
                                    ImGui::TableNextRow();
                                    ImGui::TableSetColumnIndex(0);
                                    if (ImGui::Selectable("alarm[0..11]:##bi_alarm_all", is_sel,
                                                          ImGuiSelectableFlags_SpanAllColumns)) {
                                        select_var_for_edit(summary_alarm, "alarm[0..11]");
                                    }
                                    ImGui::TableSetColumnIndex(1);
                                    ImGui::TextDisabled("(all -1)");
                                } else {
                                    for (size_t i = 0; i < d.alarms.size(); ++i) {
                                        const int32_t val = d.alarms[i];
                                        if (!filtering && val < 0) continue;
                                        const std::string key = "alarm[" + std::to_string(i) + "]";
                                        if (!matches_filter(key)) continue;
                                        RemoteInstanceVar rv;
                                        rv.name        = "alarm";
                                        rv.display     = std::to_string(val);
                                        rv.raw         = rv.display;
                                        rv.array_index = static_cast<int32_t>(i);
                                        rv.editable    = true;
                                        emit_var_row("bi", rv, key, val >= 0);
                                    }
                                }
                            }

                            ImGui::EndTable();
                        }
                    }
                }
            }

            // 2. Local Variables (user-defined instance variables)
            {
                size_t visible_local = 0;
                for (const auto& rv : d.custom_vars) {
                    if (matches_filter(rv.name)) ++visible_local;
                }

                if (!filtering || visible_local > 0) {
                    const std::string local_hdr =
                        "Local (" + std::to_string(d.custom_vars.size()) + ")###grp_local";
                    if (filtering) {
                        ImGui::SetNextItemOpen(true, ImGuiCond_Always);
                    }
                    if (ImGui::CollapsingHeader(local_hdr.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                        if (d.custom_vars.empty()) {
                            ImGui::TextDisabled("(No local variables)");
                        } else if (ImGui::BeginTable("VarTbl_Local", 2, kVarTableFlags)) {
                            ImGui::TableSetupColumn("Variable", ImGuiTableColumnFlags_WidthStretch, 0.44f);
                            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 0.56f);
                            for (const auto& rv : d.custom_vars) {
                                if (!matches_filter(rv.name)) continue;
                                emit_var_row("loc", rv, rv.name);
                            }
                            ImGui::EndTable();
                        }
                    }
                }
            }

            ImGui::EndChild();

            // Pinned quick-edit bar at bottom of detail pane (responsive width, never clips)
            ImGui::Separator();
            ImGui::TextUnformatted("Edit Variable (click any row above):");
            const float avail = ImGui::GetContentRegionAvail().x;
            const float idx_w = 50.0f;
            const float btn_w = 56.0f;
            const float sp    = ImGui::GetStyle().ItemSpacing.x * 3.0f;
            const float flex  = std::max(80.0f, avail - idx_w - btn_w - sp);
            const float name_w = flex * 0.52f;
            const float val_w  = flex - name_w;

            ImGui::SetNextItemWidth(name_w);
            ImGui::InputTextWithHint("##vname", "name (e.g. x)", var_name_, sizeof(var_name_));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(idx_w);
            ImGui::InputInt("##vidx", &var_array_idx_, 0, 0);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Array index (-1 = scalar)");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(val_w);
            const bool enter_apply = ImGui::InputTextWithHint(
                "##vval", "value", var_value_, sizeof(var_value_), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            if (ImGui::Button("Apply##inst", ImVec2(btn_w, 0.0f)) || enter_apply) {
                set_target_id = s.id;
            }
        }
    }
    ImGui::EndChild();

    if (set_target_id >= 0 && var_name_[0] != '\0') {
        state_.request_set_instance_var(set_target_id, var_name_, var_value_, var_array_idx_);
        state_.request_inspect_instance(set_target_id);
    }

    // Bottom Global Variable quick bar
    ImGui::BeginChild("GlobalVarBar", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    ImGui::TextUnformatted("Global Variable Watch / Edit:");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputTextWithHint("##gname", "global name", global_name_, sizeof(global_name_));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(55.0f);
    ImGui::InputInt("##gidx", &global_array_idx_, 0, 0);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Array index (-1 = scalar)");
    ImGui::SameLine();
    if (ImGui::Button("Get##glob")) {
        state_.request_get_global_var(global_name_, global_array_idx_);
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    ImGui::InputTextWithHint("##gval", "new value", global_value_, sizeof(global_value_));
    ImGui::SameLine();
    if (ImGui::Button("Set##glob")) {
        state_.request_set_global_var(global_name_, global_value_, global_array_idx_);
        state_.request_get_global_var(global_name_, global_array_idx_);
    }
    {
        std::lock_guard lock(state_.mutex);
        if (!state_.global_query_result.empty()) {
            ImGui::Text("Result: %s", state_.global_query_result.c_str());
        }
    }
    ImGui::EndChild();

    ImGui::EndDisabled();
}

void UiMain::render_console_tab() {
    if (ImGui::Button("Clear")) {
        std::lock_guard lock(state_.mutex);
        state_.console_lines.clear();
    }
    ImGui::SameLine();
    ImGui::Checkbox("Auto-scroll", &auto_scroll_console_);
    ImGui::Separator();

    const float repl_h = ImGui::GetFrameHeightWithSpacing() + 4.0f;
    ImGui::BeginChild("ConsoleScroll", ImVec2(0.0f, -repl_h), ImGuiChildFlags_Borders);
    {
        std::lock_guard lock(state_.mutex);
        for (const auto& line : state_.console_lines) {
            ImVec4 color(0.85f, 0.88f, 0.92f, 1.0f);
            if (line.level == "ERROR") color = ImVec4(1.0f, 0.40f, 0.40f, 1.0f);
            else if (line.level == "WARN") color = ImVec4(1.0f, 0.82f, 0.35f, 1.0f);
            else if (line.level == "DEBUG") color = ImVec4(0.60f, 0.65f, 0.72f, 1.0f);

            ImGui::TextColored(color, "[%s] [%s] %s",
                               line.level.c_str(), line.source.c_str(), line.message.c_str());
        }
        if (auto_scroll_console_ && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
            ImGui::SetScrollHereY(1.0f);
        }
    }
    ImGui::EndChild();

    const bool connected = state_.is_connected();
    ImGui::BeginDisabled(!connected);
    ImGui::SetNextItemWidth(-80.0f);
    const bool enter = ImGui::InputTextWithHint(
        "##repl", "JS REPL (e.g. gm.variable_builtin_get('room'), gm.variable_global_get('death'), gml.instance_number(all))",
        repl_input_, sizeof(repl_input_), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    const bool clicked = ImGui::Button("Eval", ImVec2(-1.0f, 0.0f));
    if ((enter || clicked) && repl_input_[0] != '\0') {
        state_.request_eval_js(repl_input_);
        repl_input_[0] = '\0';
        ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::EndDisabled();
}

void UiMain::render_marketplace_tab() {
    if (!market_auto_fetched_) {
        market_auto_fetched_ = true;
        state_.refresh_marketplace();
    }

    const bool fetching   = state_.is_registry_fetching();
    const bool installing = state_.is_registry_installing();

    // Top toolbar: Refresh, Search, Status Filter, Settings
    ImGui::BeginDisabled(fetching);
    if (ImGui::Button(fetching ? "Refreshing..." : "Refresh")) {
        state_.refresh_marketplace();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::SetNextItemWidth(220.0f);
    ImGui::InputTextWithHint("##market_search", "Search name, id, author, tag...", market_filter_, sizeof(market_filter_));

    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    static constexpr const char* kFilterLabels[] = {"All", "Updates", "Installed", "Not Installed"};
    ImGui::Combo("##market_status", &market_status_filter_, kFilterLabels, IM_ARRAYSIZE(kFilterLabels));

    ImGui::SameLine();
    if (ImGui::Button("Source...")) {
        std::lock_guard lock(state_.mutex);
        std::snprintf(market_url_buf_, sizeof(market_url_buf_), "%s", state_.registry_url.c_str());
        std::snprintf(market_mirror_buf_, sizeof(market_mirror_buf_), "%s", state_.download_mirror.c_str());
        ImGui::OpenPopup("MarketplaceSourcePopup");
    }

    if (ImGui::BeginPopup("MarketplaceSourcePopup")) {
        ImGui::TextUnformatted("Marketplace Registry Settings");
        ImGui::Separator();
        ImGui::TextDisabled("Registry Index URL:");
        ImGui::SetNextItemWidth(420.0f);
        ImGui::InputText("##reg_url", market_url_buf_, sizeof(market_url_buf_));
        ImGui::TextDisabled("Optional GitHub Mirror Prefix (e.g. https://gh-proxy.com/ , leave empty for direct):");
        ImGui::SetNextItemWidth(420.0f);
        ImGui::InputText("##reg_mirror", market_mirror_buf_, sizeof(market_mirror_buf_));
        ImGui::Spacing();
        if (ImGui::Button("Save & Refresh")) {
            state_.set_registry_settings(market_url_buf_, market_mirror_buf_);
            state_.refresh_marketplace();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset Default")) {
            std::snprintf(market_url_buf_, sizeof(market_url_buf_), "%s", kDefaultRegistryUrl);
            market_mirror_buf_[0] = '\0';
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    // Snapshot registry & installed mods under lock
    RegistryIndex index_copy;
    std::string reg_error;
    bool reg_loaded = false;
    std::string active_dl_id;
    std::unordered_map<std::string, std::string> installed_versions;
    {
        std::lock_guard lock(state_.mutex);
        index_copy   = state_.registry_index;
        reg_error    = state_.registry_error;
        reg_loaded   = state_.registry_loaded;
        active_dl_id = state_.active_download_mod_id;
        for (const auto& lm : state_.local_mods) {
            if (lm.error.empty()) {
                installed_versions[lm.id] = lm.version;
            }
        }
    }

    // Status & active download progress strip
    if (installing) {
        const uint64_t got   = state_.download_bytes();
        const uint64_t total = state_.download_total();
        const float frac = (total > 0) ? std::min(1.0f, static_cast<float>(got) / static_cast<float>(total)) : 0.0f;
        char overlay[128];
        if (total > 0) {
            std::snprintf(overlay, sizeof(overlay), "Downloading %s: %.1f / %.1f KB",
                          active_dl_id.c_str(), static_cast<double>(got) / 1024.0, static_cast<double>(total) / 1024.0);
        } else {
            std::snprintf(overlay, sizeof(overlay), "Downloading %s: %.1f KB...",
                          active_dl_id.c_str(), static_cast<double>(got) / 1024.0);
        }
        ImGui::ProgressBar(frac, ImVec2(-90.0f, 0.0f), overlay);
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(-1.0f, 0.0f))) {
            state_.cancel_marketplace_download();
        }
    } else if (!reg_error.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "Error: %s", reg_error.c_str());
    } else if (reg_loaded) {
        ImGui::TextDisabled("%zu mod(s) available | Updated: %s",
                            index_copy.mods.size(),
                            index_copy.generated_at.empty() ? "cached" : index_copy.generated_at.c_str());
    } else if (fetching) {
        ImGui::TextDisabled("Connecting to registry...");
    }

    ImGui::Separator();

    // Case-insensitive search helper
    auto to_lower_ascii = [](std::string s) {
        for (char& c : s) {
            if (static_cast<unsigned char>(c) < 128) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
        }
        return s;
    };
    const std::string q = to_lower_ascii(market_filter_);

    RegistryModEntry want_install;
    bool trigger_install = false;
    std::string want_open_url;

    ImGui::BeginChild("MarketplaceList", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None);
    if (index_copy.mods.empty()) {
        if (!fetching) {
            ImGui::TextDisabled("No mods in registry index yet. Click 'Refresh' or configure a registry URL in 'Source...'.");
        }
    } else {
        size_t shown = 0;
        for (const auto& m : index_copy.mods) {
            auto it_inst = installed_versions.find(m.id);
            const bool is_installed = (it_inst != installed_versions.end());
            const bool has_update   = is_installed && (compare_semver(m.version, it_inst->second) > 0);

            if (market_status_filter_ == 1 && !has_update) continue;
            if (market_status_filter_ == 2 && !is_installed) continue;
            if (market_status_filter_ == 3 && is_installed) continue;

            if (!q.empty()) {
                bool matched = to_lower_ascii(m.name).find(q) != std::string::npos ||
                               to_lower_ascii(m.id).find(q) != std::string::npos ||
                               to_lower_ascii(m.author).find(q) != std::string::npos ||
                               to_lower_ascii(m.description).find(q) != std::string::npos;
                if (!matched) {
                    for (const auto& t : m.tags) {
                        if (to_lower_ascii(t).find(q) != std::string::npos) {
                            matched = true;
                            break;
                        }
                    }
                }
                if (!matched) continue;
            }

            ++shown;
            ImGui::PushID(m.id.c_str());
            ImGui::BeginChild("Card", ImVec2(0.0f, 0.0f),
                              ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);

            // Title + Version + Author + Action buttons on top line
            ImGui::Text("%s", m.name.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("(%s)", m.id.c_str());
            ImGui::SameLine();
            if (has_update) {
                ImGui::TextColored(ImVec4(0.98f, 0.78f, 0.25f, 1.0f), "v%s -> v%s",
                                   it_inst->second.c_str(), m.version.c_str());
            } else {
                ImGui::TextColored(ImVec4(0.55f, 0.80f, 1.0f, 1.0f), "v%s", m.version.c_str());
            }
            if (!m.author.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("by %s", m.author.c_str());
            }
            if (m.size_bytes > 0) {
                ImGui::SameLine();
                if (m.size_bytes >= 1024ULL * 1024ULL) {
                    ImGui::TextDisabled("| %.2f MB", static_cast<double>(m.size_bytes) / (1024.0 * 1024.0));
                } else {
                    ImGui::TextDisabled("| %.1f KB", static_cast<double>(m.size_bytes) / 1024.0);
                }
            }

            if (!m.description.empty()) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(m.description.c_str());
                ImGui::PopTextWrapPos();
            }

            // Tags + Action buttons
            if (!m.tags.empty()) {
                std::string tags_str;
                for (size_t ti = 0; ti < m.tags.size(); ++ti) {
                    if (ti > 0) tags_str += "  ";
                    tags_str += "#" + m.tags[ti];
                }
                ImGui::TextColored(ImVec4(0.58f, 0.68f, 0.82f, 1.0f), "%s", tags_str.c_str());
            }

            const bool this_downloading = installing && active_dl_id == m.id;
            ImGui::BeginDisabled(installing);
            if (this_downloading) {
                ImGui::SmallButton("Downloading...");
            } else if (has_update) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.52f, 0.28f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.62f, 0.35f, 1.0f));
                if (ImGui::SmallButton("Update")) {
                    want_install    = m;
                    trigger_install = true;
                }
                ImGui::PopStyleColor(2);
            } else if (!is_installed) {
                if (ImGui::SmallButton("Install")) {
                    want_install    = m;
                    trigger_install = true;
                }
            } else {
                ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.50f, 1.0f), "Installed");
                ImGui::SameLine();
                if (ImGui::SmallButton("Reinstall")) {
                    want_install    = m;
                    trigger_install = true;
                }
            }
            ImGui::EndDisabled();

            if (!m.homepage.empty()) {
                ImGui::SameLine();
                if (ImGui::SmallButton("GitHub")) {
                    want_open_url = m.homepage;
                }
            }

            ImGui::EndChild();
            ImGui::PopID();
        }
        if (shown == 0) {
            ImGui::TextDisabled("No mods match the current search/filter.");
        }
    }
    ImGui::EndChild();

    if (trigger_install) {
        state_.install_marketplace_mod(want_install);
    }
    if (!want_open_url.empty()) {
        ShellExecuteW(owner_hwnd_, L"open", utf8_to_wide(want_open_url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

} // namespace gmml
