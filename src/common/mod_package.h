#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace gmml {

struct ModInstallResult {
    bool        ok = false;
    bool        upgraded = false;
    std::string mod_id;
    std::string mod_name;
    std::string version;
    std::string previous_version;
    size_t      files_installed = 0;
    std::string error;
};

struct ModPackResult {
    bool        ok = false;
    std::string mod_id;
    std::string version;
    size_t      files_packed = 0;
    uint64_t    archive_bytes = 0;
    std::string error;
};

struct ModRemoveResult {
    bool        ok = false;
    bool        data_removed = false;
    std::string error;
};

// Returns true if `id` is a valid, filesystem-safe mod ID (1-64 chars of A-Z, a-z, 0-9, _, -).
bool is_safe_mod_id(std::string_view id);

// Returns true if the path ends with .gmmod or .zip (case-insensitive).
bool is_mod_package_extension(const std::wstring& path);

// Validate and install (or cleanly upgrade) a .gmmod or .zip package into <mods_dir>/<id>/.
ModInstallResult install_mod_package(const std::wstring& archive_path,
                                     const std::wstring& mods_dir);

// Validate and cleanly mirror a mod directory into <mods_dir>/<id>/ (atomic swap on update).
ModInstallResult deploy_mod_directory(const std::wstring& mod_dir,
                                      const std::wstring& mods_dir);

// Pack an installed mod directory into a .gmmod (ZIP) archive, excluding VCS and OS junk files.
ModPackResult pack_mod_directory(const std::wstring& mod_dir,
                                 const std::wstring& output_path);

// Safely remove an installed mod folder under `mods_dir` (and optionally `data/<mod_id>/`).
ModRemoveResult remove_installed_mod(const std::wstring& mod_dir,
                                     const std::wstring& mods_dir,
                                     const std::wstring& data_dir,
                                     const std::string& mod_id,
                                     bool remove_data);

} // namespace gmml
