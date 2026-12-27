#include "launcher/launcher_state.h"

#include "common/ipc_protocol.h"
#include "common/log.h"
#include "common/mod_package.h"
#include "common/process_launcher.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace gmml {

namespace {

// Pure in-memory path normalization (zero filesystem syscalls) for O(1) deduplication.
std::wstring normalize_path_key(const std::wstring& path) {
    std::wstring s = std::filesystem::path(path).lexically_normal().wstring();
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return s;
}

bool is_exe_path(const std::filesystem::path& p) {
    auto ext = p.extension().wstring();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
    return ext == L".exe";
}

std::string make_display_name(const std::filesystem::path& p) {
    return wide_to_utf8(p.stem().wstring());
}

std::string ascii_to_lower(std::string s) {
    for (char& c : s) {
        if (static_cast<unsigned char>(c) < 128) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return s;
}

const char* arch_to_config(PeArch arch) {
    switch (arch) {
        case PeArch::X86: return "x86";
        case PeArch::X64: return "x64";
        default:          return "";
    }
}

PeArch arch_from_config(const std::string& s) {
    if (s == "x86") return PeArch::X86;
    if (s == "x64") return PeArch::X64;
    return PeArch::Unknown;
}

const char* runtime_to_config(GMRuntimeKind kind) {
    switch (kind) {
        case GMRuntimeKind::GM80:     return "GM80";
        case GMRuntimeKind::GM81:     return "GM81";
        case GMRuntimeKind::GMS1_VM:  return "GMS1_VM";
        case GMRuntimeKind::GMS1_YYC: return "GMS1_YYC";
        case GMRuntimeKind::GMS1_SFX: return "GMS1_SFX";
        case GMRuntimeKind::GMS2_VM:  return "GMS2_VM";
        case GMRuntimeKind::GMS2_YYC: return "GMS2_YYC";
        default:                      return "";
    }
}

GMRuntimeKind runtime_from_config(const std::string& s) {
    if (s == "GM80")     return GMRuntimeKind::GM80;
    if (s == "GM81")     return GMRuntimeKind::GM81;
    if (s == "GMS1_VM")  return GMRuntimeKind::GMS1_VM;
    if (s == "GMS1_YYC") return GMRuntimeKind::GMS1_YYC;
    if (s == "GMS1_SFX") return GMRuntimeKind::GMS1_SFX;
    if (s == "GMS2_VM")  return GMRuntimeKind::GMS2_VM;
    if (s == "GMS2_YYC") return GMRuntimeKind::GMS2_YYC;
    return GMRuntimeKind::Unknown;
}

} // namespace

void LauncherState::initialize() {
    bin_dir  = get_module_directory(nullptr);
    std::filesystem::path bin(bin_dir);
    root_dir = bin.wstring();
    mods_dir = (bin / L"mods").wstring();
    {
        std::error_code ec;
        std::filesystem::create_directories(mods_dir, ec);
    }
    data_dir = (std::filesystem::path(mods_dir).parent_path() / L"data").wstring();

    bg_stop_.store(false);
    bg_thread_ = std::thread(&LauncherState::bg_worker_loop, this);

    config_path = (bin / L"gmml_launcher.json").wstring();
    registry_cache_path = (bin / L"registry_cache.json").wstring();
    load_config();
    if (auto cached = load_cached_registry_index(registry_cache_path); cached.ok) {
        std::lock_guard lock(mutex);
        registry_index  = std::move(cached.index);
        registry_loaded = true;
    }
    refresh_local_mods();
    push_log("INFO", "Launcher", "GMML Launcher ready. Mods dir: " + wide_to_utf8(mods_dir));
    check_for_updates(false);
}

void LauncherState::shutdown() {
    dl_cancel_.store(true);
    bg_stop_.store(true);
    bg_cv_.notify_all();
    if (bg_thread_.joinable()) {
        bg_thread_.join();
    }

    if (stopping_.load() && running_process_) {
        HANDLE h = static_cast<HANDLE>(running_process_);
        if (WaitForSingleObject(h, 500) == WAIT_TIMEOUT) {
            TerminateProcess(h, 0);
            WaitForSingleObject(h, 500);
        }
    }
    clear_running_process_handle();
    disconnect();
    save_config();
}

void LauncherState::load_config() {
    std::ifstream fin(config_path);
    if (!fin) return;

    std::vector<std::wstring> need_backfill;
    try {
        auto j = nlohmann::json::parse(fin);
        if (j.contains("mods_dir") && j["mods_dir"].is_string()) {
            std::wstring cand = utf8_to_wide(j["mods_dir"].get<std::string>());
            std::error_code ec;
            if (std::filesystem::exists(cand, ec)) {
                mods_dir = cand;
                data_dir = (std::filesystem::path(mods_dir).parent_path() / L"data").wstring();
            }
        }
        if (j.contains("sort_mode") && j["sort_mode"].is_string()) {
            const std::string sm = j["sort_mode"].get<std::string>();
            std::lock_guard lock(mutex);
            sort_mode = (sm == "recent") ? GameSortMode::Recent : GameSortMode::Name;
        }
        if (j.contains("registry_url") && j["registry_url"].is_string()) {
            const std::string rurl = j["registry_url"].get<std::string>();
            if (!rurl.empty()) {
                std::lock_guard lock(mutex);
                registry_url = rurl;
            }
        }
        if (j.contains("download_mirror") && j["download_mirror"].is_string()) {
            std::lock_guard lock(mutex);
            download_mirror = j["download_mirror"].get<std::string>();
        }
        if (j.contains("skipped_update_version") && j["skipped_update_version"].is_string()) {
            std::lock_guard lock(mutex);
            skipped_update_version = j["skipped_update_version"].get<std::string>();
        }
        if (j.contains("games") && j["games"].is_array()) {
            std::lock_guard lock(mutex);
            games.reserve(j["games"].size());
            game_path_keys_.reserve(j["games"].size());
            for (const auto& item : j["games"]) {
                std::wstring raw_path = utf8_to_wide(item.value("exe_path", ""));
                if (raw_path.empty()) continue;

                std::filesystem::path p(raw_path);
                std::wstring norm_path = p.lexically_normal().wstring();
                std::wstring key = normalize_path_key(norm_path);
                if (!game_path_keys_.insert(key).second) continue;

                GameProfile prof;
                prof.name          = make_display_name(p);
                prof.name_lower    = ascii_to_lower(prof.name);
                prof.parent_lower  = ascii_to_lower(wide_to_utf8(p.parent_path().filename().wstring()));
                prof.exe_path      = std::move(norm_path);
                prof.path_key      = std::move(key);
                prof.launch_args   = item.value("launch_args", "");
                prof.last_played   = item.value("last_played", int64_t{0});
                prof.arch          = arch_from_config(item.value("arch", ""));
                prof.detected_kind = runtime_from_config(item.value("runtime", ""));
                if (item.contains("enabled_mods") && item["enabled_mods"].is_array()) {
                    for (const auto& mid : item["enabled_mods"]) {
                        if (mid.is_string()) {
                            prof.enabled_mods.insert(mid.get<std::string>());
                        }
                    }
                }

                if (prof.arch == PeArch::Unknown || prof.detected_kind == GMRuntimeKind::Unknown) {
                    need_backfill.push_back(prof.exe_path);
                }
                games.push_back(std::move(prof));
            }
            if (!games.empty() && selected_game < 0) {
                selected_game = 0;
            }
            games_version_.fetch_add(1);
        }
    } catch (...) {
        // Ignore corrupt config
    }

    // Legacy config entries without cached arch/runtime are populated asynchronously without blocking startup.
    if (!need_backfill.empty()) {
        BgJob job;
        job.kind           = BgJob::Kind::BackfillMetadata;
        job.generation     = library_gen_.load();
        job.backfill_paths = std::move(need_backfill);
        {
            std::lock_guard lock(bg_mutex_);
            bg_jobs_.push_back(std::move(job));
        }
        bg_cv_.notify_one();
    }
}

void LauncherState::save_config() {
    nlohmann::json arr = nlohmann::json::array();
    std::string sm_str = "name";
    std::string reg_url;
    std::string dl_mirror;
    std::string skipped_ver;
    {
        std::lock_guard lock(mutex);
        sm_str      = (sort_mode == GameSortMode::Recent) ? "recent" : "name";
        reg_url     = registry_url;
        dl_mirror   = download_mirror;
        skipped_ver = skipped_update_version;
        for (const auto& g : games) {
            nlohmann::json entry = {
                {"name", g.name},
                {"exe_path", wide_to_utf8(g.exe_path)},
                {"launch_args", g.launch_args},
                {"arch", arch_to_config(g.arch)},
                {"runtime", runtime_to_config(g.detected_kind)},
            };
            if (g.last_played > 0) {
                entry["last_played"] = g.last_played;
            }
            if (!g.enabled_mods.empty()) {
                std::vector<std::string> sorted_mods(g.enabled_mods.begin(), g.enabled_mods.end());
                std::sort(sorted_mods.begin(), sorted_mods.end());
                entry["enabled_mods"] = std::move(sorted_mods);
            }
            arr.push_back(std::move(entry));
        }
    }
    nlohmann::json root = {
        {"mods_dir", wide_to_utf8(mods_dir)},
        {"sort_mode", sm_str},
        {"registry_url", reg_url},
        {"download_mirror", dl_mirror},
        {"skipped_update_version", skipped_ver},
        {"games", arr},
    };
    std::lock_guard file_lock(config_file_mutex_);
    std::ofstream fout(config_path, std::ios::trunc);
    if (fout) {
        fout << root.dump(2) << "\n";
    }
}

bool LauncherState::add_game_profile_preinspected(const std::wstring& exe_path,
                                                  const PeFileInspection& info,
                                                  bool select_profile) {
    if (!info.valid) {
        push_log("WARN", "Launcher", "Skipped invalid PE file: " + wide_to_utf8(exe_path));
        return false;
    }

    std::filesystem::path p(exe_path);
    std::wstring norm_path = p.lexically_normal().wstring();
    std::wstring new_key   = normalize_path_key(norm_path);

    std::lock_guard lock(mutex);
    if (!game_path_keys_.insert(new_key).second) {
        if (select_profile) {
            for (size_t i = 0; i < games.size(); ++i) {
                if (games[i].path_key == new_key) {
                    selected_game = static_cast<int>(i);
                    break;
                }
            }
        }
        return false;
    }

    GameProfile prof;
    prof.name          = make_display_name(p);
    prof.name_lower    = ascii_to_lower(prof.name);
    prof.parent_lower  = ascii_to_lower(wide_to_utf8(p.parent_path().filename().wstring()));
    prof.exe_path      = std::move(norm_path);
    prof.path_key      = std::move(new_key);
    prof.arch          = info.arch;
    prof.detected_kind = info.detected_kind;

    games.push_back(std::move(prof));
    if (select_profile || selected_game < 0) {
        selected_game = static_cast<int>(games.size()) - 1;
    }
    games_version_.fetch_add(1);
    return true;
}

bool LauncherState::add_game_profile(const std::wstring& exe_path, bool select_profile) {
    auto info = inspect_pe_file(exe_path);
    return add_game_profile_preinspected(exe_path, info, select_profile);
}

void LauncherState::remove_game_profile(size_t index) {
    std::lock_guard lock(mutex);
    if (index >= games.size()) return;
    game_path_keys_.erase(games[index].path_key);
    games.erase(games.begin() + static_cast<ptrdiff_t>(index));
    if (games.empty()) {
        selected_game = -1;
    } else if (selected_game >= static_cast<int>(games.size())) {
        selected_game = static_cast<int>(games.size()) - 1;
    }
    games_version_.fetch_add(1);
}

size_t LauncherState::clear_game_profiles() {
    size_t count = 0;
    library_gen_.fetch_add(1);
    {
        std::lock_guard lock(mutex);
        count = games.size();
        games.clear();
        game_path_keys_.clear();
        selected_game = -1;
        games_version_.fetch_add(1);
    }
    if (count > 0) {
        push_log("INFO", "Launcher", "Cleared " + std::to_string(count) + " game(s) from the library.");
    }
    return count;
}

void LauncherState::enqueue_folder_scan(const std::wstring& folder_path) {
    std::error_code ec;
    if (!std::filesystem::is_directory(folder_path, ec)) {
        return;
    }
    push_log("INFO", "Launcher", "Scanning folder in background: " + wide_to_utf8(folder_path));
    BgJob job;
    job.kind        = BgJob::Kind::ScanFolder;
    job.generation  = library_gen_.load();
    job.folder_path = folder_path;
    {
        std::lock_guard lock(bg_mutex_);
        bg_jobs_.push_back(std::move(job));
    }
    bg_cv_.notify_one();
}

void LauncherState::handle_dropped_paths(const std::vector<std::wstring>& paths) {
    size_t direct_added = 0;
    const bool select_single = (paths.size() == 1);

    for (const auto& raw : paths) {
        std::error_code ec;
        std::filesystem::path p(raw);
        if (std::filesystem::is_directory(p, ec) && !ec) {
            enqueue_folder_scan(p.wstring());
        } else if (std::filesystem::is_regular_file(p, ec) && !ec) {
            if (is_mod_package_extension(p.wstring())) {
                install_mod_archive(p.wstring());
            } else if (is_exe_path(p)) {
                if (add_game_profile(p.wstring(), select_single)) {
                    ++direct_added;
                    push_log("INFO", "Launcher", "Added game: " + wide_to_utf8(p.wstring()));
                }
            } else {
                push_log("WARN", "Launcher", "Ignored dropped unsupported file: " + wide_to_utf8(p.wstring()));
            }
        }
    }

    if (direct_added > 0) {
        save_config();
    }
}

void LauncherState::refresh_local_mods() {
    std::vector<LocalModInfo> discovered;
    std::error_code ec;
    if (!mods_dir.empty() && std::filesystem::is_directory(mods_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(mods_dir, ec)) {
            if (ec) break;
            std::error_code entry_ec;
            if (!entry.is_directory(entry_ec) || entry_ec) continue;
            const auto manifest_path = entry.path() / L"manifest.json";
            if (!std::filesystem::is_regular_file(manifest_path, entry_ec) || entry_ec) continue;

            LocalModInfo info;
            info.id      = wide_to_utf8(entry.path().filename().wstring());
            info.mod_dir = entry.path().wstring();
            try {
                std::ifstream fin(manifest_path);
                auto j = nlohmann::json::parse(fin);
                info.id         = j.value("id", info.id);
                info.name       = j.value("name", info.id);
                info.version    = j.value("version", "0.1.0");
                info.author     = j.value("author", "Unknown");
                info.entry_file = j.value("entry", "main.js");
            } catch (const std::exception& ex) {
                info.name  = info.id;
                info.error = std::string("Invalid manifest.json: ") + ex.what();
            }
            discovered.push_back(std::move(info));
        }
    }

    std::sort(discovered.begin(), discovered.end(),
              [](const LocalModInfo& a, const LocalModInfo& b) { return a.id < b.id; });
    {
        std::lock_guard lock(mutex);
        local_mods = std::move(discovered);
    }
}

bool LauncherState::install_mod_archive(const std::wstring& archive_path) {
    auto res = install_mod_package(archive_path, mods_dir);
    if (!res.ok) {
        push_log("ERROR", "Launcher", "Failed to install mod package: " + res.error);
        return false;
    }

    refresh_local_mods();
    if (res.upgraded) {
        const std::string ver_info = res.previous_version.empty()
                                         ? ("v" + res.version)
                                         : ("v" + res.previous_version + " -> v" + res.version);
        push_log("INFO", "Launcher",
                 "Updated mod: " + res.mod_name + " (" + res.mod_id + " " + ver_info +
                 ", " + std::to_string(res.files_installed) + " files)");
    } else {
        push_log("INFO", "Launcher",
                 "Installed mod: " + res.mod_name + " (" + res.mod_id + " v" + res.version +
                 ", " + std::to_string(res.files_installed) + " files). Check it in the Mods panel to enable for a game.");
    }
    if (is_game_running()) {
        push_log("INFO", "Launcher", "Restart the running game if you want to load the updated mod.");
    }
    return true;
}

bool LauncherState::remove_local_mod(const std::string& mod_id,
                                     const std::wstring& mod_dir,
                                     bool remove_data) {
    if (is_game_running()) {
        push_log("WARN", "Launcher", "Stop the running game before removing a mod.");
        return false;
    }

    auto res = remove_installed_mod(mod_dir, mods_dir, data_dir, mod_id, remove_data);
    refresh_local_mods();

    if (!res.ok) {
        push_log("ERROR", "Launcher", "Failed to remove mod '" + mod_id + "': " + res.error);
        return false;
    }

    bool config_changed = false;
    {
        std::lock_guard lock(mutex);
        for (auto& g : games) {
            if (g.enabled_mods.erase(mod_id) > 0) {
                config_changed = true;
            }
        }
    }
    if (config_changed) {
        save_config();
    }

    std::string msg = "Removed mod: " + mod_id;
    if (res.data_removed) {
        msg += " (including user data)";
    } else if (!data_dir.empty() && is_safe_mod_id(mod_id)) {
        std::error_code ec;
        if (std::filesystem::exists(std::filesystem::path(data_dir) / utf8_to_wide(mod_id), ec) && !ec) {
            msg += " (user data preserved in data/" + mod_id + "/)";
        }
    }
    push_log("INFO", "Launcher", msg);
    return true;
}

void LauncherState::set_game_mod_enabled(size_t game_index, const std::string& mod_id, bool enabled) {
    {
        std::lock_guard lock(mutex);
        if (game_index >= games.size()) return;
        if (enabled) {
            games[game_index].enabled_mods.insert(mod_id);
        } else {
            games[game_index].enabled_mods.erase(mod_id);
        }
    }
    save_config();
}

void LauncherState::set_game_all_mods_enabled(size_t game_index, bool enabled) {
    {
        std::lock_guard lock(mutex);
        if (game_index >= games.size()) return;
        games[game_index].enabled_mods.clear();
        if (enabled) {
            for (const auto& m : local_mods) {
                if (m.error.empty()) {
                    games[game_index].enabled_mods.insert(m.id);
                }
            }
        }
    }
    save_config();
}

void LauncherState::bg_worker_loop() {
    while (true) {
        BgJob job;
        {
            std::unique_lock lock(bg_mutex_);
            bg_cv_.wait(lock, [this]() { return bg_stop_.load() || !bg_jobs_.empty(); });
            if (bg_stop_.load()) return;
            job = std::move(bg_jobs_.front());
            bg_jobs_.pop_front();
        }

        if (job.kind == BgJob::Kind::ScanFolder) {
            run_folder_scan_job(job.folder_path, job.generation);
        } else if (job.kind == BgJob::Kind::BackfillMetadata) {
            run_backfill_job(job.backfill_paths, job.generation);
        } else if (job.kind == BgJob::Kind::FetchRegistry) {
            run_fetch_registry_job();
        } else if (job.kind == BgJob::Kind::InstallRegistryMod) {
            run_install_registry_mod_job(job.registry_entry);
        } else if (job.kind == BgJob::Kind::CheckUpdate) {
            run_check_update_job(job.manual_update);
        }
    }
}

void LauncherState::refresh_marketplace() {
    if (registry_fetching_.exchange(true)) return;
    BgJob job;
    job.kind = BgJob::Kind::FetchRegistry;
    {
        std::lock_guard lock(bg_mutex_);
        bg_jobs_.push_back(std::move(job));
    }
    bg_cv_.notify_one();
}

void LauncherState::install_marketplace_mod(const RegistryModEntry& entry) {
    if (registry_installing_.exchange(true)) return;
    dl_cancel_.store(false);
    dl_bytes_.store(0);
    dl_total_.store(entry.size_bytes);
    {
        std::lock_guard lock(mutex);
        active_download_mod_id = entry.id;
    }
    BgJob job;
    job.kind           = BgJob::Kind::InstallRegistryMod;
    job.registry_entry = entry;
    {
        std::lock_guard lock(bg_mutex_);
        bg_jobs_.push_back(std::move(job));
    }
    bg_cv_.notify_one();
}

void LauncherState::cancel_marketplace_download() {
    dl_cancel_.store(true);
}

void LauncherState::set_registry_settings(const std::string& url, const std::string& mirror) {
    {
        std::lock_guard lock(mutex);
        registry_url    = url.empty() ? std::string(kDefaultRegistryUrl) : url;
        download_mirror = mirror;
    }
    save_config();
}

void LauncherState::check_for_updates(bool manual) {
    if (update_checking_.exchange(true)) return;
    BgJob job;
    job.kind          = BgJob::Kind::CheckUpdate;
    job.manual_update = manual;
    {
        std::lock_guard lock(bg_mutex_);
        bg_jobs_.push_back(std::move(job));
    }
    bg_cv_.notify_one();
}

void LauncherState::skip_update_version(const std::string& version) {
    {
        std::lock_guard lock(mutex);
        skipped_update_version = version;
    }
    save_config();
}

void LauncherState::run_check_update_job(bool manual) {
#ifndef GMML_VERSION
#define GMML_VERSION "0.1.0"
#endif
    auto info = check_for_launcher_update(GMML_VERSION, kGmmlReleasesApiUrl, &bg_stop_);
    std::string skipped_ver;
    {
        std::lock_guard lock(mutex);
        update_info    = info;
        update_checked = true;
        skipped_ver    = skipped_update_version;
        if (manual) {
            update_popup_pending = true;
        }
    }
    update_checking_.store(false);

    if (bg_stop_.load()) return;

    if (!info.ok) {
        if (manual) {
            push_log("WARN", "Updater", "Update check failed: " + info.error);
        }
        return;
    }

    if (info.update_available) {
        if (manual || info.latest_version != skipped_ver) {
            push_log("INFO", "Updater",
                     "GMML update available: v" + info.current_version + " -> v" + info.latest_version);
        }
    } else if (manual) {
        push_log("INFO", "Updater", "GMML is up to date (v" + info.current_version + ").");
    }
}

void LauncherState::run_fetch_registry_job() {
    std::string url;
    std::string mirror;
    {
        std::lock_guard lock(mutex);
        url    = registry_url;
        mirror = download_mirror;
        registry_error.clear();
    }

    auto res = fetch_registry_index(url, mirror, registry_cache_path);
    const size_t mod_count = res.ok ? res.index.mods.size() : 0;
    {
        std::lock_guard lock(mutex);
        if (res.ok) {
            registry_index  = std::move(res.index);
            registry_loaded = true;
            registry_error.clear();
        } else {
            registry_error = res.error;
        }
    }
    registry_fetching_.store(false);

    if (res.ok) {
        push_log("INFO", "Marketplace",
                 "Fetched registry index (" + std::to_string(mod_count) + " mod(s)) from " + url);
    } else {
        push_log("WARN", "Marketplace", "Failed to fetch registry index: " + res.error);
    }
}

void LauncherState::run_install_registry_mod_job(const RegistryModEntry& entry) {
    std::string mirror;
    {
        std::lock_guard lock(mutex);
        mirror = download_mirror;
    }

    auto progress_cb = [this](uint64_t got, uint64_t total) {
        dl_bytes_.store(got);
        if (total > 0) dl_total_.store(total);
    };

    auto res = install_registry_mod(entry, mods_dir, mirror, progress_cb, &dl_cancel_);
    {
        std::lock_guard lock(mutex);
        active_download_mod_id.clear();
    }
    dl_bytes_.store(0);
    dl_total_.store(0);
    registry_installing_.store(false);

    if (!res.ok) {
        push_log("ERROR", "Marketplace", "Failed to install '" + entry.id + "': " + res.error);
        return;
    }

    refresh_local_mods();
    if (res.upgraded) {
        std::string ver_info = res.previous_version.empty()
                                   ? ("v" + res.version)
                                   : ("v" + res.previous_version + " -> v" + res.version);
        push_log("INFO", "Marketplace",
                 "Updated mod '" + res.mod_name + "' (" + res.mod_id + " " + ver_info +
                 ", " + std::to_string(res.files_installed) + " files)");
    } else {
        push_log("INFO", "Marketplace",
                 "Installed mod '" + res.mod_name + "' (" + res.mod_id + " v" + res.version +
                 ", " + std::to_string(res.files_installed) + " files)");
    }
}

void LauncherState::run_folder_scan_job(const std::wstring& folder_path, uint64_t gen) {
    bg_scan_checked_.store(0);
    bg_scan_added_.store(0);
    bg_scanning_.store(true);

    size_t matched = 0;
    size_t added = 0;
    size_t checked = 0;

    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(
        folder_path, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;

    while (!ec && it != end) {
        if (bg_stop_.load() || library_gen_.load() != gen) {
            bg_scanning_.store(false);
            return;
        }

        std::error_code entry_ec;
        if (it->is_regular_file(entry_ec) && !entry_ec && is_exe_path(it->path())) {
            const std::wstring full = it->path().wstring();
            const std::wstring key  = normalize_path_key(full);
            bool already_known = false;
            {
                std::lock_guard lock(mutex);
                already_known = (game_path_keys_.find(key) != game_path_keys_.end());
            }

            ++checked;
            bg_scan_checked_.store(checked);

            if (already_known) {
                ++matched;
            } else {
                auto info = inspect_pe_file(full);
                if (bg_stop_.load() || library_gen_.load() != gen) {
                    bg_scanning_.store(false);
                    return;
                }
                if (info.valid && info.detected_kind != GMRuntimeKind::Unknown) {
                    ++matched;
                    if (add_game_profile_preinspected(full, info, false)) {
                        ++added;
                        bg_scan_added_.store(added);
                    }
                }
            }
        }

        it.increment(ec);
        if (ec) {
            ec.clear();
            break;
        }
    }

    bg_scanning_.store(false);
    if (added > 0) {
        save_config();
        push_log("INFO", "Launcher",
                 "Scanned folder: added " + std::to_string(added) + " GameMaker game(s) (" +
                 std::to_string(matched) + " detected, " + std::to_string(checked) +
                 " .exe checked) from " + wide_to_utf8(folder_path));
    } else if (matched > 0) {
        push_log("INFO", "Launcher",
                 "Scanned folder: all " + std::to_string(matched) +
                 " detected GameMaker game(s) are already in the library (" + wide_to_utf8(folder_path) + ")");
    } else {
        push_log("WARN", "Launcher",
                 "No GameMaker executables found in folder: " + wide_to_utf8(folder_path));
    }
}

void LauncherState::run_backfill_job(const std::vector<std::wstring>& paths, uint64_t gen) {
    bool updated_any = false;
    for (const auto& exe_path : paths) {
        if (bg_stop_.load() || library_gen_.load() != gen) {
            return;
        }
        auto info = inspect_pe_file(exe_path);
        if (!info.valid) continue;

        const std::wstring key = normalize_path_key(exe_path);
        std::lock_guard lock(mutex);
        for (auto& g : games) {
            if (g.path_key == key) {
                if (g.arch != info.arch || g.detected_kind != info.detected_kind) {
                    g.arch          = info.arch;
                    g.detected_kind = info.detected_kind;
                    updated_any     = true;
                }
                break;
            }
        }
    }
    if (updated_any && !bg_stop_.load() && library_gen_.load() == gen) {
        save_config();
    }
}

void LauncherState::clear_running_process_handle() {
    if (running_process_) {
        CloseHandle(static_cast<HANDLE>(running_process_));
        running_process_ = nullptr;
    }
    running_pid_.store(0);
    stopping_.store(false);
    stop_deadline_ms_ = 0;
    std::lock_guard lock(mutex);
    running_exe_path.clear();
}

void LauncherState::launch_game(size_t index) {
    if (is_game_running()) {
        push_log("WARN", "Launcher", "A game is already running. Stop it before launching another.");
        return;
    }

    std::wstring exe_path;
    std::wstring extra_args;
    std::vector<std::string> enabled_mods_vec;
    {
        std::lock_guard lock(mutex);
        if (index >= games.size()) return;
        exe_path   = games[index].exe_path;
        extra_args = utf8_to_wide(games[index].launch_args);
        enabled_mods_vec.assign(games[index].enabled_mods.begin(), games[index].enabled_mods.end());
        std::sort(enabled_mods_vec.begin(), enabled_mods_vec.end());
    }

    disconnect();
    clear_running_process_handle();
    push_log("INFO", "Launcher",
             "Launching and injecting: " + wide_to_utf8(exe_path) +
             " (" + std::to_string(enabled_mods_vec.size()) + " mod(s) enabled)");
    auto res = launch_and_inject_game(exe_path, bin_dir, mods_dir, data_dir, enabled_mods_vec, extra_args);
    if (!res.ok) {
        push_log("ERROR", "Launcher", "Launch failed: " + res.error);
        return;
    }

    running_process_ = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, res.pid);
    running_pid_.store(res.pid);
    stopping_.store(false);
    stop_deadline_ms_ = 0;
    const int64_t now_sec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    {
        std::lock_guard lock(mutex);
        running_exe_path = exe_path;
        const std::wstring key = normalize_path_key(exe_path);
        for (auto& g : games) {
            if (g.path_key == key) {
                g.last_played = now_sec;
                break;
            }
        }
        games_version_.fetch_add(1);
    }
    save_config();

    push_log("INFO", "Launcher", "Injected PID " + std::to_string(res.pid) + " (" + pe_arch_name(res.arch) + "), connecting IPC...");
    attach_pid(res.pid);
}

void LauncherState::attach_pid(uint32_t pid) {
    disconnect();
    const bool ok = ipc_.connect(
        make_ipc_pipe_name(pid),
        [this](const nlohmann::json& msg) { on_ipc_message(msg); },
        5000);
    if (!ok) {
        push_log("ERROR", "Launcher", "Failed to connect IPC pipe for PID " + std::to_string(pid));
        return;
    }
    if (running_pid_.load() != pid) {
        clear_running_process_handle();
        running_process_ = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        running_pid_.store(pid);
        stopping_.store(false);
        stop_deadline_ms_ = 0;
    }
    {
        std::lock_guard lock(mutex);
        connected_pid = pid;
    }
    push_log("INFO", "Launcher", "Connected to GMML Core in PID " + std::to_string(pid));
    request_state();
}

void LauncherState::stop_game() {
    if (stopping_.load()) return;

    uint32_t pid = running_pid_.load();
    if (pid == 0) {
        std::lock_guard lock(mutex);
        pid = connected_pid;
    }
    if (pid == 0) {
        disconnect();
        return;
    }

    HANDLE h = static_cast<HANDLE>(running_process_);
    if (!h) {
        h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        running_process_ = h;
        running_pid_.store(pid);
    }

    if (h && WaitForSingleObject(h, 0) != WAIT_TIMEOUT) {
        clear_running_process_handle();
        disconnect();
        push_log("INFO", "Launcher", "Game process (PID " + std::to_string(pid) + ") already exited.");
        return;
    }

    // Request a graceful shutdown first via WM_CLOSE so GameMaker can save state cleanly.
    struct CloseEnumCtx {
        DWORD pid = 0;
        int   posted = 0;
    } ctx{pid, 0};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<CloseEnumCtx*>(lp);
            DWORD wpid = 0;
            GetWindowThreadProcessId(hwnd, &wpid);
            if (wpid == c->pid && IsWindowVisible(hwnd)) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                ++c->posted;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));

    if (ctx.posted > 0 && h) {
        stopping_.store(true);
        stop_deadline_ms_ = GetTickCount64() + 800;
        push_log("INFO", "Launcher", "Stopping game process (PID " + std::to_string(pid) + ")...");
        return;
    }

    // No visible window to close gracefully (or process handle unavailable): terminate immediately.
    disconnect();
    if (h) {
        TerminateProcess(h, 0);
        WaitForSingleObject(h, 1000);
    }
    clear_running_process_handle();
    push_log("INFO", "Launcher", "Stopped game process (PID " + std::to_string(pid) + ").");
}

void LauncherState::poll_running_game() {
    const uint32_t pid = running_pid_.load();
    if (pid == 0) {
        if (!ipc_.is_connected()) {
            bool stale = false;
            {
                std::lock_guard lock(mutex);
                stale = (connected_pid != 0);
            }
            if (stale) {
                disconnect();
            }
        }
        return;
    }

    HANDLE h = static_cast<HANDLE>(running_process_);
    bool exited = false;
    if (h) {
        exited = (WaitForSingleObject(h, 0) != WAIT_TIMEOUT);
    } else {
        exited = !ipc_.is_connected();
    }

    if (exited) {
        const bool was_stopping = stopping_.load();
        clear_running_process_handle();
        disconnect();
        push_log("INFO", "Launcher",
                 was_stopping
                     ? ("Stopped game process (PID " + std::to_string(pid) + ").")
                     : ("Game process (PID " + std::to_string(pid) + ") exited."));
        return;
    }

    if (stopping_.load() && GetTickCount64() >= stop_deadline_ms_) {
        disconnect();
        if (h) {
            TerminateProcess(h, 0);
            WaitForSingleObject(h, 1000);
        }
        clear_running_process_handle();
        push_log("INFO", "Launcher", "Force-stopped game process (PID " + std::to_string(pid) + ").");
    }
}

void LauncherState::disconnect() {
    ipc_.disconnect();
    std::lock_guard lock(mutex);
    connected_pid = 0;
    connected_exe.clear();
    connected_runtime.clear();
    connected_arch.clear();
    builtin_count = 0;
    yyc_func_count = 0;
    frame_count = 0;
    fps = 0.0;
    room_id = -1;
    room_name.clear();
    instance_count = 0;
    mods.clear();
    instances.clear();
    selected_instance = {};
}

nlohmann::json LauncherState::parse_user_value(const std::string& raw) {
    if (raw == "true") return true;
    if (raw == "false") return false;
    if (raw == "null" || raw == "undefined") return nullptr;
    if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"') {
        return raw.substr(1, raw.size() - 2);
    }
    char* end = nullptr;
    double d = std::strtod(raw.c_str(), &end);
    if (end && *end == '\0' && !raw.empty()) {
        return d;
    }
    return raw;
}

void LauncherState::request_state() {
    ipc_.send(make_ipc_message("get_state", nlohmann::json::object(), next_req_id_++));
}

void LauncherState::request_instances(const std::string& filter) {
    ipc_.send(make_ipc_message("list_instances", {{"filter", filter}}, next_req_id_++));
}

void LauncherState::request_inspect_instance(int32_t inst_id) {
    ipc_.send(make_ipc_message("inspect_instance", {{"id", inst_id}}, next_req_id_++));
}

void LauncherState::request_set_instance_var(int32_t inst_id, const std::string& name,
                                             const std::string& raw_val, int32_t arr_idx) {
    ipc_.send(make_ipc_message("set_instance_var", {
        {"id", inst_id},
        {"name", name},
        {"array_index", arr_idx},
        {"value", parse_user_value(raw_val)},
    }, next_req_id_++));
}

void LauncherState::request_get_global_var(const std::string& name, int32_t arr_idx) {
    ipc_.send(make_ipc_message("get_global_var", {
        {"name", name},
        {"array_index", arr_idx},
    }, next_req_id_++));
}

void LauncherState::request_set_global_var(const std::string& name, const std::string& raw_val, int32_t arr_idx) {
    ipc_.send(make_ipc_message("set_global_var", {
        {"name", name},
        {"array_index", arr_idx},
        {"value", parse_user_value(raw_val)},
    }, next_req_id_++));
}

void LauncherState::request_eval_js(const std::string& code) {
    push_log("INFO", "REPL", "> " + code);
    ipc_.send(make_ipc_message("eval_js", {{"code", code}}, next_req_id_++));
}

void LauncherState::push_log(const std::string& level, const std::string& source, const std::string& message) {
    std::lock_guard lock(mutex);
    console_lines.push_back(ConsoleLine{level, source, message});
    while (console_lines.size() > 1000) {
        console_lines.pop_front();
    }
}

void LauncherState::on_ipc_message(const nlohmann::json& msg) {
    const std::string type = msg.value("type", "");
    const auto payload     = msg.value("payload", nlohmann::json::object());

    if (type == "log") {
        push_log(payload.value("level", "INFO"),
                 payload.value("source", "Core"),
                 payload.value("message", ""));
        return;
    }

    std::lock_guard lock(mutex);
    if (type == "hello") {
        connected_pid     = payload.value("pid", connected_pid);
        connected_exe     = payload.value("exe", "");
        connected_arch    = payload.value("arch", "");
        connected_runtime = payload.value("runtime", "");
        builtin_count     = payload.value("builtin_count", 0ULL);
        yyc_func_count    = payload.value("yyc_func_count", 0ULL);
        step_hooked       = payload.value("step_hooked", false);
        draw_hooked       = payload.value("draw_hooked", false);
    } else if (type == "state_snapshot") {
        connected_runtime = payload.value("runtime", connected_runtime);
        connected_arch    = payload.value("arch", connected_arch);
        builtin_count     = payload.value("builtin_count", builtin_count);
        yyc_func_count    = payload.value("yyc_func_count", yyc_func_count);
        frame_count       = payload.value("frame", 0ULL);
        fps               = payload.value("fps", 0.0);
        room_id           = payload.value("room_id", -1);
        room_name         = payload.value("room_name", "");
        instance_count    = payload.value("instance_count", 0ULL);

        mods.clear();
        if (payload.contains("mods") && payload["mods"].is_array()) {
            for (const auto& m : payload["mods"]) {
                RemoteModInfo info;
                info.id      = m.value("id", "");
                info.name    = m.value("name", "");
                info.version = m.value("version", "");
                info.author  = m.value("author", "");
                info.enabled = m.value("enabled", true);
                info.loaded  = m.value("loaded", false);
                info.error   = m.value("error", "");
                mods.push_back(std::move(info));
            }
        }
    } else if (type == "instances_list") {
        instances.clear();
        if (payload.contains("instances") && payload["instances"].is_array()) {
            for (const auto& it : payload["instances"]) {
                RemoteInstanceSummary s;
                s.id           = it.value("id", -1);
                s.object_index = it.value("object_index", -1);
                s.object_name  = it.value("object_name", "");
                s.x            = it.value("x", 0.0);
                s.y            = it.value("y", 0.0);
                s.hspeed       = it.value("hspeed", 0.0);
                s.vspeed       = it.value("vspeed", 0.0);
                s.sprite_index = it.value("sprite_index", -1);
                s.image_index  = it.value("image_index", 0.0);
                s.visible      = it.value("visible", true);
                s.solid        = it.value("solid", false);
                if (it.contains("bbox") && it["bbox"].is_array() && it["bbox"].size() == 4) {
                    for (int i = 0; i < 4; ++i) s.bbox[i] = it["bbox"][i].get<double>();
                }
                instances.push_back(std::move(s));
            }
        }
    } else if (type == "instance_detail") {
        selected_instance = {};
        if (payload.value("found", false)) {
            selected_instance.valid                = true;
            selected_instance.summary.id           = payload.value("id", -1);
            selected_instance.summary.object_index = payload.value("object_index", -1);
            selected_instance.summary.object_name  = payload.value("object_name", "");
            selected_instance.summary.x            = payload.value("x", 0.0);
            selected_instance.summary.y            = payload.value("y", 0.0);
            selected_instance.summary.hspeed       = payload.value("hspeed", 0.0);
            selected_instance.summary.vspeed       = payload.value("vspeed", 0.0);
            selected_instance.summary.sprite_index = payload.value("sprite_index", -1);
            selected_instance.summary.image_index  = payload.value("image_index", 0.0);
            selected_instance.summary.visible      = payload.value("visible", true);
            selected_instance.summary.solid        = payload.value("solid", false);
            if (payload.contains("bbox") && payload["bbox"].is_array() && payload["bbox"].size() == 4) {
                for (int i = 0; i < 4; ++i) selected_instance.summary.bbox[i] = payload["bbox"][i].get<double>();
            }
            if (payload.contains("builtin_groups") && payload["builtin_groups"].is_array()) {
                for (const auto& grp : payload["builtin_groups"]) {
                    RemoteInstanceVarGroup g;
                    g.name = grp.value("name", "");
                    if (grp.contains("vars") && grp["vars"].is_array()) {
                        for (const auto& v : grp["vars"]) {
                            RemoteInstanceVar rv;
                            rv.name        = v.value("name", "");
                            rv.display     = v.value("display", "");
                            rv.raw         = v.value("raw", rv.display);
                            rv.array_index = v.value("array_index", -1);
                            rv.editable    = v.value("editable", true);
                            g.vars.push_back(std::move(rv));
                        }
                    }
                    selected_instance.builtin_groups.push_back(std::move(g));
                }
            }
            if (payload.contains("alarms") && payload["alarms"].is_array()) {
                for (const auto& a : payload["alarms"]) selected_instance.alarms.push_back(a.get<int32_t>());
            }
            if (payload.contains("custom_vars") && payload["custom_vars"].is_array()) {
                for (const auto& cv : payload["custom_vars"]) {
                    RemoteInstanceVar rv;
                    rv.name        = cv.value("name", "");
                    rv.display     = cv.value("display", "");
                    rv.raw         = cv.value("raw", rv.display);
                    rv.array_index = cv.value("array_index", -1);
                    rv.editable    = cv.value("editable", true);
                    selected_instance.custom_vars.push_back(std::move(rv));
                }
            }
        }
    } else if (type == "global_var_result") {
        global_query_result = payload.value("name", "") + " = " + payload.value("display", "undefined");
    } else if (type == "eval_result") {
        const bool ok = payload.value("ok", false);
        const std::string out = payload.value("output", "");
        console_lines.push_back(ConsoleLine{ok ? "INFO" : "ERROR", "REPL", out});
    }
}

} // namespace gmml
