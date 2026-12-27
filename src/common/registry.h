#pragma once

#include "common/http_client.h"
#include "common/mod_package.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace gmml {

inline constexpr const char* kDefaultRegistryUrl =
    "https://gamemaker-modding.github.io/gmml-registry/index.json";

struct RegistryModEntry {
    std::string              id;
    std::string              name;
    std::string              version;
    std::string              author;
    std::string              description;
    std::vector<std::string> tags;
    std::string              repo;
    std::string              homepage;
    std::string              release_url;
    std::string              download_url;
    std::string              sha256;
    uint64_t                 size_bytes = 0;
    std::string              published_at;
    std::string              min_gmml_version;
};

struct RegistryIndex {
    int                           schema_version = 1;
    std::string                   generated_at;
    std::string                   source_url;
    std::vector<RegistryModEntry> mods;
};

struct RegistryFetchResult {
    bool          ok = false;
    RegistryIndex index;
    std::string   error;
};

// SemVer comparator (<0 if a < b, 0 if equal, >0 if a > b). Handles optional 'v' prefix and '-prerelease'.
int compare_semver(const std::string& a, const std::string& b);

// Parse an index.json string into RegistryIndex.
bool parse_registry_index_json(const std::string& raw_json,
                               const std::string& source_url,
                               RegistryIndex& out_index,
                               std::string& out_error);

// Fetch index.json from a registry URL (optionally through a mirror prefix) and update local cache file.
RegistryFetchResult fetch_registry_index(const std::string& registry_url,
                                         const std::string& mirror_prefix = "",
                                         const std::filesystem::path& cache_path = {});

// Load previously cached index.json from disk (returns ok=false if cache missing/invalid).
RegistryFetchResult load_cached_registry_index(const std::filesystem::path& cache_path);

// Download a registry mod's .gmmod archive, verify its SHA-256 checksum, and install/upgrade into mods_dir.
ModInstallResult install_registry_mod(const RegistryModEntry& entry,
                                      const std::wstring& mods_dir,
                                      const std::string& mirror_prefix = "",
                                      HttpProgressCallback on_progress = nullptr,
                                      const std::atomic<bool>* cancel_flag = nullptr);

} // namespace gmml
