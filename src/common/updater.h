#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace gmml {

inline constexpr const char* kGmmlRepoUrl        = "https://github.com/GameMaker-Modding/gmml";
inline constexpr const char* kGmmlReleasesUrl    = "https://github.com/GameMaker-Modding/gmml/releases";
inline constexpr const char* kGmmlReleasesApiUrl = "https://api.github.com/repos/GameMaker-Modding/gmml/releases/latest";

struct LauncherUpdateInfo {
    bool        ok = false;
    bool        has_release = false;
    bool        update_available = false;
    std::string current_version;
    std::string latest_version;
    std::string release_tag;
    std::string release_name;
    std::string release_url;
    std::string download_url;
    uint64_t    download_size_bytes = 0;
    std::string published_at;
    std::string release_notes;
    std::string error;
};

// Parse a GitHub Releases API JSON response and compare against `current_version`.
bool parse_github_release_json(const std::string& raw_json,
                               const std::string& current_version,
                               LauncherUpdateInfo& out);

// Check GitHub Releases for a newer version of GMML (uses WinHTTP with system proxy).
LauncherUpdateInfo check_for_launcher_update(const std::string& current_version,
                                             const std::string& api_url = kGmmlReleasesApiUrl,
                                             const std::atomic<bool>* cancel_flag = nullptr);

} // namespace gmml
